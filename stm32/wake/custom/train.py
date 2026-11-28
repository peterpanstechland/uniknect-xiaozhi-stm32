"""Train a two-second Mandarin keyword detector and export a standalone C header."""
import argparse
import hashlib
import json
import wave
from pathlib import Path

import torch
from torch import nn

HERE = Path(__file__).resolve().parent
BUILD = HERE.parents[1] / "build"
WORD = "nihao_xiaozhi"
LABELS = (WORD, "other", "noise")
RATE = 16000
CHANNELS = 12


def frontend(pcm):
    """Match model.c: periodic Hann, FFT magnitude, 40 mel bands, 10 signed MFCCs."""
    windows = pcm.float().unfold(0, 640, 320)
    hann = torch.hann_window(640, periodic=True)
    magnitude = torch.fft.rfft(windows * hann / 32768, n=1024).abs()[:, :257]
    low, high = torch.log1p(torch.tensor([20., 4000.]) / 700)
    positions = (torch.log1p(torch.arange(257) * RATE / 1024 / 700) - low) * 41 / (high - low) - 1
    bank = (1 - (positions[:, None] - torch.arange(40)).abs()).clamp_min(0)
    logmel = (magnitude @ bank).clamp_min(torch.finfo(torch.float32).tiny).log()
    dct = (2 / 40)**.5 * torch.cos(torch.pi / 40 * (torch.arange(40)[:, None] + .5) * torch.arange(10))
    scaled = 2 * (logmel @ dct)
    return (scaled.sign() * (scaled.abs() + .5).floor()).clamp(-128, 127).to(torch.int8)


def load_split(root, split, seen):
    features, labels = [], []
    for label in LABELS:
        files = sorted((root / split / label).glob("*.wav"))
        if not files:
            raise ValueError(f"缺少录音 {root / split / label}，请先采集。")
        for path in files:
            with wave.open(str(path), "rb") as src:
                if src.getparams()[:4] != (1, 2, RATE, 2 * RATE):
                    raise ValueError(f"需要 2 秒、单声道、16 kHz、16 位 PCM WAV：{path}")
                data = src.readframes(2 * RATE)
            if len(data) != 4 * RATE:
                raise ValueError(f"音频文件不完整：{path}")
            digest = hashlib.sha256(data).digest()
            if digest in seen:
                raise ValueError(f"重复录音：{path} 与 {seen[digest]}")
            seen[digest] = path
            features.append(frontend(torch.frombuffer(bytearray(data), dtype=torch.int16)))
            labels.append(label == WORD)
    x = torch.stack(features).float().transpose(1, 2) / 128
    return x, torch.tensor(labels, dtype=torch.float32)


class KeywordNet(nn.Module):
    def __init__(self):
        super().__init__()
        self.conv = nn.Conv1d(10, CHANNELS, kernel_size=5, stride=2)
        self.fc = nn.Linear(4 * CHANNELS, 1)

    def forward(self, x):
        # Keep the sequence of four syllables by pooling into four temporal regions.
        x = self.conv(x).relu()
        x = nn.functional.avg_pool1d(x, kernel_size=12)
        return self.fc(x.flatten(1)).flatten()


def errors(scores, labels, threshold):
    positive = labels == 1
    detected = scores >= threshold
    return dict(positive=int(positive.sum()), negative=int((~positive).sum()),
                misses=int((positive & ~detected).sum()), false_accepts=int((~positive & detected).sum()))


def choose_threshold(scores, labels):
    candidates = sorted(set(scores.tolist()))
    edges = [candidates[0] - 1, *[(a + b) / 2 for a, b in zip(candidates, candidates[1:])], candidates[-1] + 1]
    def loss(t):
        e = errors(scores, labels, t)
        return (e["misses"] / e["positive"] + e["false_accepts"] / e["negative"], e["false_accepts"])
    return min(edges, key=loss)


def export(model, threshold, path):
    def numbers(t):
        return ",\n    ".join(", ".join(f"{float(x):.9e}f" for x in row)
                              for row in t.detach().reshape(-1).split(10))
    params = [("kws_kernel", model.conv.weight), ("kws_conv_bias", model.conv.bias),
              ("kws_dense", model.fc.weight), ("kws_dense_bias", model.fc.bias)]
    header = "#pragma once\n#include <stdint.h>\n"
    for name, tensor in params:
        header += f"static const float {name}[{tensor.numel()}] = {{\n    {numbers(tensor)}\n}};\n"
    header += f"static const float kws_threshold = {threshold:.9e}f;\n"
    header += (HERE / "inference.inc").read_text(encoding="utf8")
    path.write_text(header, encoding="utf8")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--data", type=Path, default=BUILD / "wake-data" / "nihao_xiaozhi-reviewed")
    p.add_argument("--out", type=Path)
    p.add_argument("--augment", action="store_true", help="仅增强训练录音，单独导出候选模型")
    p.add_argument("--epochs", type=int, default=120)
    a = p.parse_args()
    if a.out is None:
        a.out = BUILD / "wake-models" / (WORD + "-augmented" if a.augment else WORD)
    if a.epochs < 1:
        p.error("--epochs must be positive")
    torch.manual_seed(71)
    torch.set_num_threads(2)
    seen = {}
    try:
        train, valid, test = (load_split(a.data, name, seen) for name in ("train", "valid", "test"))
    except ValueError as exc:
        p.exit(2, f"{exc}\n")
    x, y = train
    source_count = len(y)
    if a.augment:
        from augment import generate
        augmented_data = generate(a.data, BUILD / "wake-augmented", WORD)
        examples, targets = load_split(augmented_data, "train", seen)
        x, y = torch.cat((x, examples)), torch.cat((y, targets))
        print(f"{source_count} 条真人训练录音，{len(targets)} 条增强录音，来源见 {augmented_data / 'manifest.json'}", flush=True)
        # Standardize using the training set, then fold this transform into
        # the exported convolution so device inference retains its original ABI.
        mean = x.mean(dim=(0, 2), keepdim=True)
        scale = x.std(dim=(0, 2), keepdim=True).clamp_min(.01).reciprocal()
        x = (x - mean) * scale
    val_x = (valid[0] - mean) * scale if a.augment else valid[0]
    model = KeywordNet()
    opt = torch.optim.AdamW(model.parameters(), lr=.005)
    criterion = nn.BCEWithLogitsLoss(pos_weight=(1 - y).sum() / y.sum())
    best_loss = float("inf")
    for epoch in range(a.epochs):
        for batch in torch.randperm(len(y)).split(32):
            # +/- 160 ms alignment augmentation, replicating edge frames.
            offsets = torch.randint(-8, 9, (len(batch), 1))
            ix = (torch.arange(99) + offsets).clamp(0, 98)
            augmented = x[batch].gather(2, ix[:, None, :].expand(-1, 10, -1))
            opt.zero_grad()
            loss = criterion(model(augmented), y[batch])
            loss.backward()
            opt.step()
        with torch.no_grad():
            val_loss = float(criterion(model(val_x), valid[1]))
            if val_loss < best_loss:
                best_loss = val_loss
                best = {k: v.clone() for k, v in model.state_dict().items()}
    model.load_state_dict(best)
    with torch.no_grad():
        if a.augment:
            reference = model(val_x)
            model.conv.weight.mul_(scale.reshape(1, 10, 1))
            model.conv.bias.sub_((model.conv.weight * mean.reshape(1, 10, 1)).sum(dim=(1, 2)))
            torch.testing.assert_close(model(valid[0]), reference, atol=1e-4, rtol=1e-4)
        validation = model(valid[0])
        threshold = choose_threshold(validation, valid[1])
        report = {"keyword": "你好小智", "sample_rate": RATE, "seconds": 2, "threshold": threshold,
                  "validation": errors(validation, valid[1], threshold),
                  "test": errors(model(test[0]), test[1], threshold)}
        if a.augment:
            report["training"] = dict(original=source_count, augmented=len(targets), total=len(y),
                                      manifest=str(augmented_data / "manifest.json"))
    a.out.mkdir(parents=True, exist_ok=True)
    export(model, threshold, a.out / "nihao_xiaozhi.h")
    (a.out / "metrics.json").write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf8")
    print(json.dumps(report, ensure_ascii=False, indent=2))
    print(f"C 模型导出到 {a.out / 'nihao_xiaozhi.h'}")


if __name__ == "__main__":
    main()
