"""Exercise the real Cortex-M classifier with public PCM samples and a fixed XiaoZhi turn."""
import argparse
from pathlib import Path
import hashlib
import io
import subprocess
import sys
import time
import urllib.request
import wave

import serial
from install_model import install, stage

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from watch_board import BoardLog, LOG_PATH

hashes = {
    "no": "21e2b640385e4a751d480a87ae5a1633a6ff00e838b0e2ad48b22f8034e946d8",
    "noise": "7f9cbb350f20ea8aafcd43a9386d8490241f9da64da6d3ad624e2aa36fe2029c",
    "yes": "b40e137a9d25bbdf135e03fa0f6bff4696d0bfc203aef8bc73b27c9428ba5a92",
}

def sample(word):
    name = word + "_1000ms.wav"
    path = root / "build/kws-fixtures" / name
    if not path.exists():
        url = "https://raw.githubusercontent.com/tensorflow/tflite-micro/main/tensorflow/lite/micro/examples/micro_speech/testdata/"
        path.parent.mkdir(parents=True, exist_ok=True)
        data = urllib.request.urlopen(url + name, timeout=20).read()
        if hashlib.sha256(data).hexdigest() != hashes[word]:
            raise ValueError("Unexpected fixture download")
        path.write_bytes(data)
    data = path.read_bytes()
    if hashlib.sha256(data).hexdigest() != hashes[word]:
        raise ValueError("Wrong fixture checksum: " + word)
    with wave.open(io.BytesIO(data)) as audio:
        if audio.getparams()[:4] != (1, 2, 16000, 16000):
            raise ValueError("Expected one second of mono signed 16-bit PCM")
        return audio.readframes(16000)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--at", default="COM7")
    parser.add_argument("--console", default="COM4")
    args = parser.parse_args()
    pcm = {word: sample(word) for word in hashes}
    LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
    with serial.Serial(args.at, 115200, timeout=1, write_timeout=6) as at, \
         serial.Serial(args.console, 115200, timeout=.25) as uart, LOG_PATH.open("a",encoding="utf8") as stream:
        log = BoardLog(stream)
        def wait(prefix, timeout=40):
            until = time.monotonic()+timeout
            while time.monotonic() < until:
                line = log.read(uart)
                if line.startswith(prefix):
                    return line
                if "FAILED" in line or "MODEL MISSING" in line or line in ("KWS TEST HIT","KWS TEST REJECT"):
                    raise RuntimeError(line)
            raise TimeoutError(prefix)
        install(at)
        subprocess.run([sys.executable, root/"run_ram.py","--platform","xiaozhi-wake"],check=True)
        wait("KWS ARMED",120)
        try:
            for word, data in pcm.items():
                stage(at,data,"UFS:kw_sample.pcm")
                uart.write(b"KWSTEST\r")
                wait("KWS TEST HIT" if word == "yes" else "KWS TEST REJECT")
            wait("LISTENING")
            time.sleep(.55)
            uart.write(b"TALK\r")
            wait("XZ COLD TEST MIC DISCARDED")
            wait("XZ FIXTURE ANSWER SEVEN")
            wait("PLAY_END",90)
            wait("KWS ARMED",30)
            log.write("PC","KWS PCM AND XIAOZHI TEST PASS")
        finally:
            at.write(b'AT+QFDEL="UFS:kw_sample.pcm"\r')
            at.read_until(b"OK\r\n")

if __name__ == "__main__":
    main()
