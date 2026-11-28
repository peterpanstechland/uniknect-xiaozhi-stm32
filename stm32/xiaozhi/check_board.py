"""Load the SRAM firmware and exercise the official service with the board's fixed WAV."""
import argparse
import re
from pathlib import Path
import subprocess
import sys
import time

import serial

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root))
from watch_board import BoardLog, LOG_PATH


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--console", default="COM4")
    parser.add_argument("--platform", choices=("xiaozhi", "xiaozhi-mqtt"), default="xiaozhi")
    parser.add_argument("--monitor", action="store_true")
    sample = parser.add_mutually_exclusive_group()
    sample.add_argument("--long-sample", action="store_true", help="use the board's 96-frame fixture for the second turn")
    sample.add_argument("--long-reply", action="store_true", help="use the counting prompt in UFS:xz_longreply.wav for the second turn")
    parser.add_argument("--cold-mic", action="store_true", help="locally exercise and discard first-press microphone capture, then send the known fixture")
    args = parser.parse_args()
    mqtt = args.platform == "xiaozhi-mqtt"
    pong = "XZ MQTT PINGRESP" if mqtt else "WS PONG"
    LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
    with LOG_PATH.open("a", encoding="utf-8") as stream, serial.Serial(args.console, 115200, timeout=.3) as port:
        log = BoardLog(stream)
        history = []
        def wait_for(prefix, timeout):
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                line = log.read(port)
                if line:
                    history.append(line)
                if prefix == pong and line in ("KEY PRESS", "READY"):
                    # A physical turn resets the firmware's idle-ping timer.
                    end = time.monotonic() + (190 if line == "KEY PRESS" else timeout)
                if line.startswith(prefix):
                    return line
                if line in ("TURN FAILED", "AI CONNECT FAILED", "STACK OVERFLOW") or line.endswith(" FAILED"):
                    raise RuntimeError(line)
            raise TimeoutError(prefix)

        def boot():
            port.reset_input_buffer()
            subprocess.run([sys.executable, root/"run_ram.py", "--platform", args.platform], check=True)
            wait_for("XZ BOUND / MQTT CONFIG RECEIVED" if mqtt else "XZ BOUND / WSS CONFIG RECEIVED", 120)
            wait_for("PRESS TO TALK", 120)

        log.write("PC", "小智实板测试：固定样音，STM32 通过 4G 直连")
        try:
            boot()
            for turn in (1, 2):
                index = len(history)
                if turn == 1 and args.cold_mic:
                    port.write(b"TESTCOLD\r")
                    wait_for("LISTENING", 3)
                    time.sleep(.45)
                    port.write(b"TALK\r")
                else:
                    if turn == 2 and args.long_reply:
                        port.write(b"TESTREPLY\r")
                    else:
                        port.write(b"TEST6\r" if turn == 2 and args.long_sample else b"TEST\r")
                if turn == 1:
                    wait_for("XZ HELLO OK", 60)
                wait_for("TURN ON SESSION 1", 30)
                wait_for("XZ LISTEN STOP", 60)
                wait_for("XZ FIRST OPUS", 60)
                wait_for("XZ PLAY START", 30)
                check = wait_for("XZ PLAY CHECK", 180)
                wait_for("PLAY_END", 180)
                wait_for("READY", 10)
                events = history[index:]
                if turn == 1 and args.cold_mic and (
                    "MIC STOP SERIAL" not in events or "XZ COLD TEST MIC DISCARDED" not in events
                    or events.index("LISTENING") > next(i for i,line in enumerate(events) if line.startswith("XZ HELLO OK"))
                ):
                    raise RuntimeError("首次按键并行录音或提前结束检查失败")
                starts = int(re.search(r"starts=(\d+)", check)[1])
                if "XZ STT RECEIVED" not in events or starts != 1 + events.count("XZ UFS ROTATE"):
                    raise RuntimeError("未核验出语音识别结果，或播放期间发生了缓冲中断")
                if turn == 2 and args.long_reply:
                    duration = int(re.search(r"audio=(\d+)", check)[1])
                    timing = next(line for line in events if line.startswith("XZ LATENCY "))
                    buffering = int(re.search(r"buffer=(\d+)", timing)[1])
                    if duration < 13000 or buffering > 2000 or not any(
                        line.startswith("XZ PLAY BUFFER") and line.endswith("STREAMING") for line in events
                    ):
                        raise RuntimeError(f"长回复需要至少 13 秒音频，首包后 2 秒内开始流式播放。{check} / {timing}")
                    gaps = [int(re.fullmatch(r"XZ NEXT PLAY gap=(\d+) ms", line)[1])
                            for line in events if line.startswith("XZ NEXT PLAY ")]
                    if len(gaps) != starts - 1 or any(gap > 600 for gap in gaps):
                        raise RuntimeError(f"长回复文件换段耗时超出 600 ms 或缺少回执：{gaps}")
                elif "XZ FIXTURE ANSWER SEVEN" not in events:
                    raise RuntimeError("固定算术样音未核验出答案七")
                handshake = "XZ MQTT CONNACK OK" if mqtt else "XZ WSS UPGRADE OK"
                if events.count(handshake) != int(turn == 1):
                    raise RuntimeError("会话复用检查失败")
                if mqtt and (events.count("XZ UDP CHANNEL OPEN") != int(turn == 1) or
                             not any(line.startswith("XZ UDP seq_tx=") for line in events)):
                    raise RuntimeError("未核验出 UDP 语音通道")
                if turn == 1:
                    wait_for(pong, 60)
            if mqtt:
                port.write(b"END\r")
                wait_for("XZ UDP SESSION ENDED", 10)
                wait_for("PRESS TO TALK", 20)
                index = len(history)
                port.write(b"TEST\r")
                wait_for("TURN ON SESSION 2", 30)
                wait_for("XZ PLAY CHECK", 90)
                wait_for("READY", 12)
                events = history[index:]
                if ("XZ UDP CHANNEL OPEN" not in events or "XZ FIXTURE ANSWER SEVEN" not in events or
                        "XZ MQTT CONNACK OK" in events):
                    raise RuntimeError("结束对话后没有在既有 MQTT 连接上重新建立 UDP 并回答固定提问")
            log.write("PC", "XZ BOARD TEST PASS")
            boot()
        except Exception as exc:
            log.write("PC", f"XZ BOARD TEST FAILED: {exc}")
            raise
        if args.monitor:
            log.follow(port)


if __name__ == "__main__":
    main()
