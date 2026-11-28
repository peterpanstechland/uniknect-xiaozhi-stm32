"""Host PCM decoding and speech bounds used only with labeled enrollment clips."""
from math import gcd
import wave

import numpy as np
from scipy.ndimage import binary_closing, label, median_filter
from scipy.signal import butter, resample_poly, sosfilt

RATE, HOP = 16000, 320


def read_pcm(path):
    with wave.open(str(path), "rb") as wav:
        if (wav.getnchannels(), wav.getsampwidth()) != (1, 2):
            raise ValueError(f"需要单声道 16 位 PCM：{path}")
        rate = wav.getframerate()
        pcm = np.frombuffer(wav.readframes(wav.getnframes()), "<i2").astype("float32")
    if rate != RATE:
        divisor = gcd(rate, RATE)
        pcm = resample_poly(pcm, RATE // divisor, rate // divisor).astype("float32")
    return pcm


def enrollment_bounds(pcm):
    # Energy locates speech in the labeled enrollment clip only.
    filtered = sosfilt(butter(3, [300, 4000], fs=RATE, btype="bandpass", output="sos"), pcm)
    blocks = filtered[:len(pcm) // HOP * HOP].reshape(-1, HOP)
    db = 10 * np.log10(1 + np.mean(blocks ** 2, axis=1))
    floor = max(np.percentile(db, 15) + 10, np.percentile(db, 96) - 22, 28)
    voiced = np.pad(median_filter(db, 5) > floor, 8)
    groups, count = label(binary_closing(voiced, structure=np.ones(8)))
    if not count:
        raise ValueError("录音中找不到连续人声")
    spans = (np.flatnonzero(groups == i)[[0, -1]] - 8 for i in range(1, count + 1))
    start, end = max(spans, key=lambda span: span[1] - span[0])
    return int(max(0, start - 1)), int(min(len(db) - 1, end + 1))
