"""Replay a trained CNN and a template confirmation gate without changing the device."""
import argparse
import json
from pathlib import Path
import re

import numpy as np
import torch

from evaluate_templates import OFFSETS, enroll, stream_score, template_votes
from train import BUILD, WORD, KeywordNet, frontend
from wake_audio import HOP, RATE, read_pcm


def load_cnn(directory):
    header = (directory / "nihao_xiaozhi.h").read_text(encoding="utf8")
    cnn = KeywordNet().eval()
    arrays = ("kws_kernel", "kws_conv_bias", "kws_dense", "kws_dense_bias")
    for name, param in zip(arrays, cnn.parameters()):
        body = re.search(name + r"\[\d+\]\s*=\s*\{([^}]+)", header).group(1)
        values = torch.tensor([float(x.strip().removesuffix("f")) for x in body.split(",")])
        param.copy_(values.reshape(param.shape))
    threshold = float(re.search(r"kws_threshold = ([^;]+)f;", header).group(1))
    return cnn, threshold


def replay(pcm, cnn, cnn_threshold, templates, template_threshold):
    # Preserve history while scanning. The template may finish before the word
    # reaches the CNN's preferred position in its two-second input window.
    frames = frontend(torch.from_numpy(np.pad(pcm, (HOP, 0))))
    windows = frames.unfold(0, 99, 4).float() / 128
    cnn_votes = cnn(windows).numpy() >= cnn_threshold
    ends = np.arange(98, len(frames), 4)
    votes = template_votes(frames.numpy()[:, 1:].astype("float32"), ends, templates)
    confirmed = (votes[1:] >= template_threshold) & (votes[:-1] >= template_threshold)
    hits = cnn_votes[1:] & cnn_votes[:-1]
    recent = np.convolve(confirmed.astype(int), np.ones(5, dtype=int))[:len(hits)] > 0
    return bool(np.any(recent & hits))


@torch.no_grad()
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=BUILD / "wake-data/nihao_xiaozhi-reviewed")
    parser.add_argument("--model", type=Path, required=True)
    args = parser.parse_args()
    torch.set_num_threads(2)
    cnn, threshold = load_cnn(args.model)
    templates = enroll(args.data)
    # Obtain the template threshold exclusively from unshifted validation takes.
    val = [(p.parent.name, stream_score(np.pad(read_pcm(p), (24000, 12000)), templates))
           for p in sorted((args.data / "valid").glob("*/*.wav"))]
    low = min(s for lab, s in val if lab == WORD)
    high = max(s for lab, s in val if lab != WORD)
    template_threshold = (low + high) / 2 if high < low else high + .001
    report = {"cnn_threshold": threshold, "template_threshold": template_threshold}
    for split in ("valid", "test"):
        rows, negatives = [], []
        for path in sorted((args.data / split).glob("*/*.wav")):
            pcm = read_pcm(path)
            positive = path.parent.name == WORD
            if not positive:
                negatives.append(pcm)
            fixed_window = frontend(torch.from_numpy(pcm)).T[None].float() / 128
            score = float(cnn(fixed_window).item())
            offsets = [replay(np.pad(pcm, (2 * RATE + offset, RATE)), cnn, threshold, templates,
                              template_threshold) for offset in OFFSETS]
            rows.append(dict(file=path.name, positive=positive, cnn_score=score,
                             cnn_accept=score >= threshold, stream_hits=offsets))
        continuous = np.concatenate(negatives)
        report[split] = dict(clips=rows, negative_stream_seconds=len(continuous) / RATE,
                             negative_stream_hit=replay(continuous, cnn, threshold, templates, template_threshold))
        for row in rows:
            print(split, row["file"], "target" if row["positive"] else "other",
                  "CNN", int(row["cnn_accept"]), "stream", sum(row["stream_hits"]), "/", len(OFFSETS))
        print("continuous negatives", split, report[split]["negative_stream_hit"])
    (args.model / "candidate-check.json").write_text(json.dumps(report, indent=2), encoding="utf8")


if __name__ == "__main__":
    main()
