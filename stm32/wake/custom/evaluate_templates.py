"""Evaluate a personal Mandarin keyword template matcher on continuous MFCC windows."""
import argparse
import json
from pathlib import Path

import numpy as np
import torch

from train import BUILD, RATE, WORD, frontend
from wake_audio import HOP, enrollment_bounds, read_pcm

STEPS = 16
DURATIONS = np.arange(24, 68, 4)
OFFSETS = range(0, 1280, 160)  # Eight placements within one 80 ms decision period.


def features(pcm):
    return frontend(torch.from_numpy(pcm)).numpy()[:, 1:].astype("float32")


def positions(end, duration):
    return end - duration + (2 * np.arange(STEPS) + 1) * duration // (2 * STEPS)


def enroll(data):
    templates, positive = [], []
    for group in (WORD, "other"):
        for path in sorted((data / "train" / group).glob("*.wav")):
            pcm = read_pcm(path)
            try:
                start, end = enrollment_bounds(pcm)
            except ValueError as exc:
                raise ValueError(f"{path}: {exc}") from exc
            templates.append(features(pcm)[positions(end, end - start)])
            positive.append(group == WORD)
    if sum(positive) < 2 or all(positive):
        raise ValueError("需要至少两条唤醒词和一条其他人声录音")
    templates = np.stack(templates)
    return templates, np.maximum(templates.std(axis=(0, 1)), 2), np.array(positive)


def template_votes(frames, ends, model):
    templates, scale, positive = model
    offsets = positions(0, DURATIONS[:, None])
    votes = []
    for end in ends:
        windows = frames[end + offsets]
        delta = (windows[:, None] - templates[None]) / scale
        quarters = np.minimum(delta ** 2, 16).reshape(len(windows), len(templates), 4, -1).mean(axis=-1)
        distance = .6 * quarters.mean(axis=-1) + .4 * quarters.max(axis=-1)
        target = np.partition(distance[:, positive], 1, axis=1)[:, :2].mean(axis=1)
        other = distance[:, ~positive].min(axis=1)
        votes.append(np.minimum(other - target, 1 - target).max())
    return np.asarray(votes)


def stream_score(pcm, model):
    frames = features(np.pad(pcm, (HOP, 0)))
    votes = template_votes(frames, range(max(DURATIONS), len(frames), 4), model)
    # Two consecutive matching windows are required for a wake event.
    return float(np.max(np.minimum(votes[1:], votes[:-1]))) if len(votes) > 1 else None


def evaluate(data, split, model):
    rows = []
    for path in sorted((data / split).glob("*/*.wav")):
        pcm = read_pcm(path)
        scores = [stream_score(np.pad(pcm, (24000 + offset, 12000)), model) for offset in OFFSETS]
        rows.append(dict(file=path.name, label=path.parent.name, scores=scores))
    return rows


def summary(rows, threshold):
    pos = [r["scores"] for r in rows if r["label"] == WORD]
    neg = [r["scores"] for r in rows if r["label"] != WORD]
    return dict(positive=len(pos), negative=len(neg),
                misses=sum(s[0] < threshold for s in pos),
                false_accepts=sum(s[0] >= threshold for s in neg),
                clips_missed_at_any_offset=sum(min(s) < threshold for s in pos),
                clips_falsely_accepted_at_any_offset=sum(max(s) >= threshold for s in neg))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--data", type=Path, default=BUILD / "wake-data/nihao_xiaozhi-reviewed")
    parser.add_argument("--out", type=Path, default=BUILD / "wake-models/mandarin-template-evaluation.json")
    args = parser.parse_args()
    torch.set_num_threads(2)
    model = enroll(args.data)
    valid = evaluate(args.data, "valid", model)
    # Calibrate on the original recording alignment. Offset sweeps are a separate
    # stress test. Neither test recordings nor their scores set the threshold.
    weakest = min(r["scores"][0] for r in valid if r["label"] == WORD)
    strongest = max(r["scores"][0] for r in valid if r["label"] != WORD)
    threshold = (strongest + weakest) / 2 if weakest > strongest else strongest + .001
    test = evaluate(args.data, "test", model)
    results = {"validation": summary(valid, threshold), "test": summary(test, threshold)}
    fresh = [row for row in test if "-supp1_" in row["file"]]
    if fresh:
        results["new_test_only"] = summary(fresh, threshold)
    negative = np.concatenate([read_pcm(args.data / "test" / r["label"] / r["file"])
                               for r in test if r["label"] != WORD])
    score = stream_score(negative, model)
    results["continuous"] = dict(seconds=len(negative) / RATE, triggered=score >= threshold)
    additional = {}
    for folder in ("wake-pilot-01/data/test/other", "wake-diagnosis-tts", "wake-diagnosis-speechcommands"):
        for path in sorted((BUILD / folder).glob("*.wav")):
            additional[f"{folder}/{path.name}"] = stream_score(np.pad(read_pcm(path), (24000, 12000)), model)
    results["extra_negative"] = dict(clips=len(additional), false_accepts=sum(s >= threshold for s in additional.values()))
    report = dict(threshold=threshold, summary=results, validation=valid, test=test, extra_scores=additional)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf8")
    print(json.dumps(results, ensure_ascii=False, indent=2))
    print(f"离线评估结果已保存到 {args.out}")


if __name__ == "__main__":
    main()
