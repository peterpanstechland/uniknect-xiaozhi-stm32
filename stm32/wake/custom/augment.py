"""Generate reproducible keyword examples using original training recordings only."""
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import wave

import numpy as np
from scipy.signal import resample_poly

from wake_audio import HOP, RATE, enrollment_bounds, read_pcm

CLIP = RATE * 2
VARIANTS = 24
SEED = 2311


def rms(samples):
    return max(1., float(np.sqrt(np.mean(samples ** 2))))


def mix_speech(voice, background, rng):
    # Resampling changes speaking rate and pitch together. Keep all foreground
    # samples inside the two-second example, even after slowing the clip.
    speed = max(int(rng.integers(86, 117)), (100 * len(voice) + CLIP - 1) // CLIP)
    voice = resample_poly(voice, 100, speed)
    gain_db = float(rng.uniform(-8, 3))
    snr_db = float(rng.uniform(9, 30))
    delay = int(rng.integers(180, 740))
    echo_gain = float(rng.choice([0, 0, .08, .16]))
    voice = voice * 10 ** (gain_db / 20)
    fade = min(128, len(voice) // 2)
    if fade:
        ramp = np.linspace(0, 1, fade, dtype="float32")
        voice[:fade] *= ramp
        voice[-fade:] *= ramp[::-1]
    offset = int(rng.integers(0, CLIP - len(voice) + 1))
    mix = background * (rms(voice) / (rms(background) * 10 ** (snr_db / 20)))
    mix[offset:offset + len(voice)] += voice
    echo_count = min(len(voice), CLIP - offset - delay)
    if echo_gain and echo_count > 0:
        mix[offset + delay:offset + delay + echo_count] += voice[:echo_count] * echo_gain
    return mix, dict(speed_percent=speed, offset_samples=offset, gain_db=gain_db,
                     snr_db=snr_db, echo_samples=delay, echo_gain=echo_gain)


def generate(data, parent, word):
    sources = sorted(p for group in (word, "other", "noise") for p in (data / "train" / group).glob("*.wav"))
    digest = hashlib.sha256(Path(__file__).read_bytes() + Path(__file__).with_name("wake_audio.py").read_bytes())
    for path in sources:
        digest.update(path.relative_to(data).as_posix().encode())
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    parent.mkdir(parents=True, exist_ok=True)
    dest = parent / digest.hexdigest()[:16]
    manifest = dest / "manifest.json"
    if manifest.is_file():
        return dest
    rng = np.random.default_rng(SEED)
    noise = [(p, read_pcm(p)) for p in sources if p.parent.name == "noise"]
    if not noise:
        raise ValueError("训练集中缺少真实环境声")
    rows = []
    with TemporaryDirectory(dir=parent) as tmp:
        stage = Path(tmp) / "dataset"
        for group in (word, "other", "noise"):
            (stage / "train" / group).mkdir(parents=True)
        for p in sources:
            group = p.parent.name
            pcm = read_pcm(p)
            if group != "noise":
                try:
                    first, last = enrollment_bounds(pcm)
                except ValueError as exc:
                    raise ValueError(f"{p}: {exc}") from exc
                start, end = first * HOP, (last + 1) * HOP
            for i in range(VARIANTS + (4 if group == word else 0)):
                noise_path, bed = noise[int(rng.integers(len(noise)))]
                shift = int(rng.integers(CLIP))
                background = np.roll(bed, shift)
                label = group
                if group == "noise":
                    gain = float(rng.uniform(-9, 3))
                    mix = (.7 * np.roll(pcm, shift // 2) + .3 * background) * 10 ** (gain / 20)
                    params = dict(gain_db=gain)
                else:
                    left, right = max(0, start - 6 * HOP), min(CLIP, end + 6 * HOP)
                    if i >= VARIANTS:
                        # Retain less than half the voiced span to create a partial phrase.
                        keep = int((end - start) * rng.uniform(.31, .46))
                        if i % 2:
                            left = end - keep
                        else:
                            right = start + keep
                        label = "other"
                    mix, params = mix_speech(pcm[left:right], background, rng)
                    params.update(foreground_start=left, foreground_end=right)
                mix *= min(1., 32000 / max(1., float(np.max(np.abs(mix)))))
                rel = Path("train") / label / f"{group}-{p.stem}-{i:02}.wav"
                with wave.open(str(stage / rel), "wb") as f:
                    f.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
                    f.writeframes(np.rint(mix).astype("<i2").tobytes())
                rows.append(dict(file=rel.as_posix(), source=p.relative_to(data).as_posix(),
                                 noise=noise_path.relative_to(data).as_posix(), noise_shift=shift, **params))
        (stage / "manifest.json").write_text(json.dumps(dict(seed=SEED, items=rows), ensure_ascii=False), encoding="utf8")
        try:
            stage.rename(dest)
        except OSError:
            if not manifest.is_file():
                raise
    return dest
