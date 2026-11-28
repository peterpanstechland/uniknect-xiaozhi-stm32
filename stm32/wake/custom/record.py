"""Record labeled 16 kHz WAVs from the running board's INMP441 via ST-LINK."""
import argparse
from contextlib import contextmanager
from datetime import datetime
import io
from pathlib import Path
import re
import struct
import subprocess
import sys
import time
import wave

from elftools.elf.elffile import ELFFile
from pyocd.core.helpers import ConnectHelper
from pyocd.probe.stlink_probe import StlinkProbe

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_DATA = ROOT / "build/wake-data/nihao_xiaozhi-reviewed"
ELF = ROOT / "build/xiaozhi-wake-lcd-slot/voice.elf"
MANDARIN_ELF = ROOT / "build/xiaozhi-mandarin-lcd-slot/voice.elf"
CAPTURE_ELF = ROOT / "build/mic-capture-ram/voice.elf"
RATE, RING = 16000, 4096
# WakeCapture begins with two halves of 128 stereo I2S frames of four halfwords each.
PCM_OFFSET = 2 * 128 * 4 * 2


def connect():
    probes = [probe for probe in ConnectHelper.get_all_connected_probes(blocking=False)
              if isinstance(probe, StlinkProbe)]
    if len(probes) != 1:
        raise RuntimeError(f"需要一个 ST-LINK，目前检测到 {len(probes)} 个调试器")
    return ConnectHelper.session_with_chosen_probe(
        unique_id=probes[0].unique_id, blocking=False, target_override="cortex_m",
        frequency=2000000, options={"connect_mode":"attach","resume_on_disconnect":False})


def symbols_on_board(ap, path):
    with path.open("rb") as src:
        elf = ELFFile(src)
        vector = elf.get_section_by_name(".isr_vector").data()
        symbols = {s.name:s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
        handler = symbols["DMA1_Stream3_IRQHandler"] & ~1
        section = elf.get_section_by_name(".text")
        offset = handler - section["sh_addr"]
        code = section.data()[offset:offset+32]
    if (ap.read32(0xe000ed08) != 0x20000000 or
        bytes(ap.read_memory_block8(0x20000000, len(vector))) != vector or
        bytes(ap.read_memory_block8(handler, len(code))) != code):
        return None
    return symbols


def locate(ap, symbols):
    base = ap.read32(symbols["capture"])
    if not 0x20000000 <= base <= 0x20050000 - PCM_OFFSET - 2*RING:
        raise RuntimeError("麦克风采样缓冲尚未就绪")
    return symbols["produced"], base + PCM_OFFSET, symbols["active"]


def installed_assistant(ap):
    for path in (ROOT/"build/xiaozhi-mandarin-sensors-lcd-slot/voice.elf",
                 ROOT/"build/xiaozhi-wake-sensors-lcd-slot/voice.elf", MANDARIN_ELF, ELF):
        if not path.is_file():
            continue
        with path.open("rb") as src:
            lcd = ELFFile(src).get_section_by_name(".lcd")
            expected, address = lcd.data(), lcd["sh_addr"]
        for i in range(0, len(expected), 4096):
            block = expected[i:i+4096]
            if bytes(ap.read_memory_block8(address+i, len(block))) != block:
                break
        else:
            return path
    raise RuntimeError("板上 LCD 资源与要恢复的语音助手不一致，已保留当前程序")


@contextmanager
def microphone_session(check):
    with connect() as session:
        ap = session.target.selected_core.ap
        sampler = symbols_on_board(ap, CAPTURE_ELF) if CAPTURE_ELF.is_file() else None
        assistant = None if sampler else symbols_on_board(ap, installed_assistant(ap))
        if not (sampler or assistant):
            raise RuntimeError("板上程序与录音工具不匹配，请先加载当前小智 SRAM 版")
        if check:
            yield ap, locate(ap, sampler or assistant)
            return
        if sampler:
            installed_assistant(ap)
    if not CAPTURE_ELF.exists():
        subprocess.run([sys.executable, str(ROOT/"build.py"), "--platform", "mic-capture"], check=True)
    print("准备进入本地录音模式。录完或按 Ctrl+C 后会恢复小智。", flush=True)
    try:
        if not sampler:
            subprocess.run([sys.executable, str(ROOT/"run_ram.py"), "--platform", "mic-capture"], check=True)
        with connect() as session:
            ap = session.target.selected_core.ap
            symbols = symbols_on_board(ap, CAPTURE_ELF)
            if not symbols:
                raise RuntimeError("录音程序未启动")
            until = time.monotonic() + 3
            while not ap.read8(symbols["active"]):
                if time.monotonic() >= until:
                    raise RuntimeError("本地录音程序未取得 I²S 采样")
                time.sleep(.05)
            time.sleep(.35)  # Allow the INMP441 to settle after its I²S clock starts.
            yield ap, locate(ap, symbols)
    finally:
        subprocess.run([sys.executable, str(ROOT/"lcd/load_slot.py"), "--sram-only"], check=True)


def read_clip(ap, counter, base, active, seconds, hint):
    start = ap.read32(counter)
    print(f"【正在录音 · 2 秒】现在{hint}。", flush=True)
    result = bytearray()
    size = round(seconds*RATE)*2
    deadline = time.monotonic()+seconds+2
    while len(result)<size:
        if time.monotonic()>deadline or not ap.read8(active):
            raise RuntimeError("未收到完整的两秒麦克风数据，请重录本条")
        end = ap.read32(counter)
        available = (end-start) & 0xffffffff
        if available>RING-128:
            raise RuntimeError("采集丢帧，请重录本条")
        if available<128:
            time.sleep(.008)
            continue
        index=start%RING
        count=min(available, RING-index, (size-len(result))//2)
        chunk=bytes(ap.read_memory_block8(base+2*index,2*count))
        if ((ap.read32(counter)-start) & 0xffffffff) > RING-128:
            raise RuntimeError("采样缓冲被覆盖，请重录本条")
        result.extend(chunk)
        start=(start+count)&0xffffffff
    return bytes(result)


WORD = "nihao_xiaozhi"
# The three groups use different sentences so the last group tests new speech.
OTHER_PROMPTS = {
    "train": ("你好", "小智", "我刚才说了什么", "今天天气怎么样", "你好小李", "小智同学", "帮我把灯打开", "我去倒杯水"),
    "valid": ("小智早上好", "我想听音乐", "把声音调小一点", "你好小张"),
    "test": ("小智来一下", "天气预报怎么说", "把窗户打开", "中午吃点什么"),
}

# Keep these new recordings identifiable across interrupted sessions. New test
# recordings are for evaluation only and use different takes from enrollment.
SUPPLEMENT = (
    ("train", WORD, ("平时距离自然说“你好小智”", "稍快说“你好小智”",
                     "稍慢说“你好小智”", "退远一点说“你好小智”")),
    ("train", "other", tuple(f"只说“{s}”" for s in
                            ("你好小张", "好小智", "你好小", "你好小朱", "你好小张", "你好小周"))),
    ("valid", WORD, ("按平时语速说“你好小智”",)),
    ("valid", "other", ("只说“你好小郑”",)),
    ("test", WORD, ("用自然语速说“你好小智”", "换个距离稍快说“你好小智”")),
    ("test", "other", ("只说“你好小张”", "只说“好小智”")),
)


def review_clip(pcm):
    import winsound

    audio = io.BytesIO()
    with wave.open(audio, "wb") as wav:
        wav.setparams((1, 2, RATE, 0, "NONE", "not compressed"))
        wav.writeframes(pcm)
    wav_bytes = audio.getvalue()
    print("【录音结束】正在用电脑回放刚才的两秒。", flush=True)
    while True:
        try:
            winsound.PlaySound(wav_bytes, winsound.SND_MEMORY | winsound.SND_NODEFAULT)
        except RuntimeError:
            input("电脑回放失败。请检查音频输出后按回车再听，或按 Ctrl+C 退出。")
            continue
        answer = input("听到的内容符合本条提示就按回车保存，R 重录，P 再听：").strip().lower()
        if answer == "":
            return wav_bytes
        if answer == "r":
            return None


def collect(ap, capture, data, speaker, split, label, count, resume=False, prompts=None):
    counter, base, active = capture
    destination = data / split / label
    destination.mkdir(parents=True, exist_ok=True)
    completed = min(count, sum(1 for _ in destination.glob(f"{speaker}_*.wav"))) if resume else 0
    if completed == count:
        return
    print(f"\n{split} / {label}，每条 2 秒，保存到 {destination}")
    for i in range(completed, count):
        if prompts is not None:
            hint = prompts[i]
        elif label == "other":
            phrases = OTHER_PROMPTS[split]
            hint = f"说“{phrases[i % len(phrases)]}”"
        elif label == WORD:
            hint = "完整说一次“你好小智”"
        else:
            hint = "安静两秒，让麦克风录下桌边的环境声"
        while True:
            input(f"[{i+1}/{count}] 准备{hint}。先按回车，看到【正在录音】再开始。")
            if not ap.read8(active):
                raise RuntimeError("本地麦克风采样已停止")
            try:
                pcm = read_clip(ap, counter, base, active, 2, hint)
            except RuntimeError as exc:
                print(exc)
                continue
            wav_bytes = review_clip(pcm)
            if wav_bytes is not None:
                break
        name = speaker + "_" + datetime.now().strftime("%Y%m%d_%H%M%S_%f") + ".wav"
        partial = (destination / name).with_suffix(".part")
        partial.write_bytes(wav_bytes)
        partial.replace(destination / name)
        peak = max(abs(v) for v, in struct.iter_unpack("<h", pcm))
        print(f"已保存 {name}，峰值 {peak}/32768")


def main():
    p=argparse.ArgumentParser(description=__doc__)
    mode = p.add_mutually_exclusive_group()
    mode.add_argument("--check",action="store_true",help="只检查采样计数，不读取或保存声音")
    mode.add_argument("--complete-set", action="store_true", help="补录真人对照和独立评估样本，然后在本机训练")
    mode.add_argument("--supplement", action="store_true", help="仅补录相似词和不同语速的正例，再训练并评估")
    p.add_argument("--label",choices=("nihao_xiaozhi","other","noise"),default="nihao_xiaozhi")
    p.add_argument("--split",choices=("train","valid","test"),default="train")
    p.add_argument("--speaker",default="speaker01")
    p.add_argument("--count",type=int,default=10)
    p.add_argument("--data",type=Path,default=DEFAULT_DATA)
    args=p.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,40}",args.speaker) or args.count<1:
        p.error("speaker 请用字母、数字、下划线或短横线；count 需大于零")
    if args.supplement:
        input("本轮共 16 条。准备好后按回车连接板子，等每条显示【正在录音】再说。")
    with microphone_session(args.check) as (ap, capture):
        counter,base,active=capture
        if args.check:
            a=ap.read32(counter); t=time.monotonic()
            time.sleep(.25)
            hz=((ap.read32(counter)-a)&0xffffffff)/(time.monotonic()-t)
            if not 14500<hz<17500: raise RuntimeError(f"采样计数异常，{hz:.0f} Hz")
            print(f"ST-LINK 已连接，INMP441 约 {hz:.0f} Hz，本次未采集声音")
            return
        if args.supplement:
            for split, label, prompts in SUPPLEMENT:
                collect(ap, capture, args.data, args.speaker + "-supp1", split, label,
                        len(prompts), resume=True, prompts=prompts)
        elif not args.complete_set:
            collect(ap, capture, args.data, args.speaker, args.split, args.label, args.count)
            return
        else:
            for split, positives, backgrounds in (("train", 10, 4), ("valid", 3, 2), ("test", 3, 2)):
                for label, count in ((WORD, positives), ("other", len(OTHER_PROMPTS[split])), ("noise", backgrounds)):
                    collect(ap, capture, args.data, args.speaker, split, label, count, resume=True)
    print("真人录音采集完成，开始本机训练。")
    train_cmd = [sys.executable, "-X", "utf8", str(Path(__file__).with_name("train.py")), "--data", str(args.data)]
    if args.supplement:
        train_cmd.append("--augment")
    subprocess.run(train_cmd, check=True)
    if args.supplement:
        subprocess.run([sys.executable, "-X", "utf8", str(Path(__file__).with_name("evaluate_templates.py")),
                        "--data", str(args.data)], check=True)


if __name__=="__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("录音已结束。")
