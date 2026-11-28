"""Stage a fixed synthetic question for check_board.py --long-reply (Windows)."""
import argparse
import io
import os
from pathlib import Path
import subprocess
import tempfile
import time
import wave

import serial


def counting_wav(count):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "prompt.wav"
        command = """
Add-Type -AssemblyName System.Speech
$s = New-Object System.Speech.Synthesis.SpeechSynthesizer
try {
    $s.SelectVoice('Microsoft Zira Desktop')
    $s.Rate = 3
    $s.SetOutputToWaveFile($env:XZ_PROMPT_WAV)
    $s.Speak("Please count slowly from one to $env:XZ_PROMPT_COUNT in Chinese. Say each number, and do not skip any numbers.")
} finally { $s.Dispose() }
"""
        subprocess.run(["powershell", "-NoProfile", "-NonInteractive", "-Command",
                        "$ErrorActionPreference='Stop'\n" + command], check=True,
                       env={**os.environ, "XZ_PROMPT_WAV": str(path), "XZ_PROMPT_COUNT": count})
        pcm = subprocess.check_output(["ffmpeg", "-v", "error", "-i", path, "-f", "s16le",
                                       "-ar", "8000", "-ac", "1", "pipe:1"])
    size = 96 * 480 * 2
    if not pcm or len(pcm) > size:
        raise ValueError("Synthetic prompt must fit in the 96-frame recording")
    output = io.BytesIO()
    with wave.open(output, "wb") as wav:
        wav.setparams((1, 2, 8000, 0, "NONE", "not compressed"))
        wav.writeframes(pcm.ljust(size, b"\0"))
    return output.getvalue()


def stage(port, data, name="UFS:xz_longreply.wav"):
    if name not in ("UFS:xz_longreply.wav", "UFS:kw_fda8eee7.bin", "UFS:kw_sample.pcm"):
        raise ValueError("Unknown project asset")
    def command(text):
        port.write(text.encode("ascii") + b"\r")

    def expect(prefix):
        deadline = time.monotonic() + 8
        while time.monotonic() < deadline:
            line = port.readline().strip()
            if line.startswith(prefix):
                return line
            if b"ERROR" in line:
                raise RuntimeError(line)
        raise TimeoutError(prefix)

    command(f'AT+QFOPEN="{name}",1')
    handle = int(expect(b"+QFOPEN:").split(b":")[1])
    expect(b"OK")
    try:
        for pos in range(0, len(data), 4096):
            block = data[pos:pos + 4096]
            command(f"AT+QFWRITE={handle},{len(block)},5")
            expect(b"CONNECT")
            port.write(block)
            count = int(expect(b"+QFWRITE:").split(b":")[1].split(b",")[0])
            expect(b"OK")
            if count != len(block):
                raise IOError("Incomplete test file")
        command(f"AT+QFSEEK={handle},0,0")
        expect(b"OK")
        for pos in range(0, len(data), 4096):
            block = data[pos:pos + 4096]
            command(f"AT+QFREAD={handle},{len(block)}")
            count = int(expect(b"CONNECT ").split()[1])
            if count != len(block) or port.read(count) != block:
                raise IOError("Test file failed readback")
            expect(b"OK")
    finally:
        command(f"AT+QFCLOSE={handle}")
        expect(b"OK")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--at", required=True, help="EC200U USB AT port")
    parser.add_argument("--count", choices=("twenty", "thirty"), default="twenty")
    args = parser.parse_args()
    data = counting_wav(args.count)
    with serial.Serial(args.at, 115200, timeout=1, write_timeout=5) as port:
        stage(port, data)
    print("Verified UFS:xz_longreply.wav, 96 frames, 5.76 seconds")
