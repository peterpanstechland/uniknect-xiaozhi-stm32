"""Prove auto endpointing, two replies on one UDP session, and wake rearming."""
import argparse
import re
import subprocess
import sys
import time
from pathlib import Path

import serial

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from watch_board import BoardLog, LOG_PATH


def run(uart, log, check_volume, official_lcd=False):
    def wait(pattern, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            event = log.read(uart)
            match = re.fullmatch(pattern, event)
            if match:
                return match
            if event.startswith(("XZ REPLY INCOMPLETE", "XZ AUTO LISTEN TIMEOUT", "AI CONNECT FAILED")):
                raise RuntimeError(event)
        raise TimeoutError(pattern)

    loader = [root/"lcd/load_slot.py"] if official_lcd else [root/"run_ram.py", "--platform", "xiaozhi-wake"]
    subprocess.run([sys.executable, *loader], check=True)
    wake_prompt = wait(r"SAY (?:YES|NIHAO XIAOZHI)", 60)[0]
    if check_volume:
        level, maximum = map(int, wait(r"SPEAKER VOLUME (\d+)/(\d+)", 12).groups())
        delta = -1 if level else 1
        try:
            uart.write(b"VOL-\r" if delta < 0 else b"VOL+\r")
            wait(f"SPEAKER VOLUME {level + delta}/{maximum}", 5)
        finally:
            uart.write(b"VOL+\r" if delta < 0 else b"VOL-\r")
        wait(f"SPEAKER VOLUME {level}/{maximum}", 5)
    uart.write(b"TALK\r")
    session = wait(r"XZ AUTO SESSION (\d+) LISTEN 1", 30)[1]
    for turn in (1, 2):
        wait("LISTENING", 5)
        time.sleep(0.7)
        uart.write(b"TEST\r")  # Known question in the live encoder, with a silent tail.
        wait("XZ LIVE FIXTURE START", 5)
        if official_lcd:
            wait("LCD STT SUBTITLE", 25)
        wait("XZ STT RECEIVED", 25)
        if official_lcd:
            wait("LCD TTS SUBTITLE", 25)
        wait("XZ FIXTURE ANSWER SEVEN", 25)
        wait("XZ AUTO PLAYBACK DRAINED", 75)
        wait(f"XZ AUTO SESSION {session} LISTEN {turn + 1}", 5)
    wait("LISTENING", 5)
    uart.write(b"END\r")
    wait("XZ UDP SESSION ENDED", 12)
    wait("KWS ARMED / " + wake_prompt, 15)
    wait(wake_prompt, 4)
    log.write("PC", "PASS: two streaming fixtures answered seven, one UDP session, wake rearmed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--console", default="COM4")
    parser.add_argument("--check-volume", action="store_true")
    parser.add_argument("--official-lcd", action="store_true")
    args = parser.parse_args()
    LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
    with serial.Serial(args.console, 115200, timeout=.25) as console, LOG_PATH.open("a", encoding="utf8") as stream:
        run(console, BoardLog(stream), args.check_volume, args.official_lcd)
