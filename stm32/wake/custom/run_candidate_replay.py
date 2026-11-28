"""Build or temporarily run the Mandarin cascade on a NUCLEO-F413ZH, then restore the assistant."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import time
import wave

from elftools.elf.elffile import ELFFile
import torch

from evaluate_templates import enroll
from record import ROOT, DEFAULT_DATA, connect, installed_assistant, symbols_on_board

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT))
from lcd.load_slot import load, openocd

RAM, END = 0x20000000, 0x20050000
LINKER = """ENTRY(replay_entry)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 320K }
SECTIONS {
 .isr_vector : { KEEP(*(.isr_vector)) } > RAM
 .text : { *(.text*) *(.rodata*) } > RAM
 .ARM.exidx : { *(.ARM.exidx*) } > RAM
 .data : { *(.data*) } > RAM
 .bss (NOLOAD) : { . = ALIGN(8); _sbss = .; *(.bss*) *(COMMON) . = ALIGN(8); _ebss = .; } > RAM
 PROVIDE(end = _ebss);
 ASSERT(_ebss + 8192 < 0x20050000, "replay buffer overflow")
}
"""


def fingerprint(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def build(model, data, report):
    torch.set_num_threads(2)
    templates, scale, positive = enroll(data)
    rows = ["{" + ",".join("{" + ",".join(map(str, frame.astype(int))) + "}" for frame in t) + "}"
            for t in templates]
    header = (f"#define TEMPLATE_COUNT {len(templates)}\n#define TARGET_COUNT {positive.sum()}\n"
              "static const int8_t patterns[TEMPLATE_COUNT][16][9] = {\n" + ",\n".join(rows) + "};\n"
              "static const float spread[9] = {" + ",".join(f"{x:.9e}f" for x in scale) + "};\n"
              f"static const float match_threshold = {report['template_threshold']:.9e}f;\n")
    (model / "candidate_templates.h").write_text(header, encoding="ascii")
    linker = model / "replay.ld"
    linker.write_text(LINKER, encoding="ascii")
    packages = Path(os.environ.get("PLATFORMIO_PACKAGES_DIR", Path.home() / ".platformio/packages"))
    arm = Path(os.environ.get("ARM_GCC_BIN", packages / "toolchain-gccarmnoneeabi/bin"))
    cmsis = Path(os.environ.get("KWS_CMSIS_DIR", packages / "framework-cmsis/CMSIS"))
    includes = [model, ROOT, ROOT / "wake", cmsis / "NN/Include", cmsis / "DSP/Include", cmsis / "Core/Include"]
    subprocess.run([arm / "arm-none-eabi-gcc", "-O2", "-g", "-mcpu=cortex-m4", "-mthumb", "-mfpu=fpv4-sp-d16",
                    "-mfloat-abi=hard", "-ffunction-sections", "-fdata-sections", "-DARM_MATH_CM4",
                    *["-I" + str(p) for p in includes], HERE / "candidate_replay.c", ROOT / "wake/model.c",
                    "-T", linker, "-Wl,--gc-sections", "-nostartfiles", "--specs=nano.specs",
                    "--specs=nosys.specs", "-lm", "-o", model / "replay.elf"], check=True)
    hashes = {name: fingerprint(model / name) for name in ("replay.elf", "nihao_xiaozhi.h", "candidate-check.json")}
    (model / "replay-build.json").write_text(json.dumps(hashes, indent=2), encoding="utf8")


def check_image(path):
    with path.open("rb") as f:
        e = ELFFile(f)
        if e["e_machine"] != "EM_ARM" or not e.little_endian:
            raise ValueError("诊断镜像须为小端 ARM ELF")
        for s in e.iter_segments():
            if s["p_type"] == "PT_LOAD":
                if not RAM <= s["p_paddr"] == s["p_vaddr"] <= s["p_vaddr"] + s["p_memsz"] <= END:
                    raise ValueError("诊断 ELF 超出 SRAM")
        vector = e.get_section_by_name(".isr_vector")
        sp, entry = struct.unpack("<II", vector.data())
        if vector["sh_addr"] != RAM or sp != END or entry != e["e_entry"] or not (RAM < entry < END and entry & 1):
            raise ValueError("诊断入口无效")
        symbols = {s.name: s["st_value"] for s in e.get_section_by_name(".symtab").iter_symbols()}
        return entry, symbols


def check_restore_image():
    with connect() as session:
        ap = session.target.selected_core.ap
        if not symbols_on_board(ap, installed_assistant(ap)):
            raise RuntimeError("板上运行程序与待恢复的助手不匹配")


def run(model, data, report):
    path = model / "replay.elf"
    hashes = json.loads((model / "replay-build.json").read_text(encoding="utf8"))
    for name in ("replay.elf", "nihao_xiaozhi.h", "candidate-check.json"):
        if fingerprint(model / name) != hashes[name]:
            raise RuntimeError("模型或评估结果已变化，请先重新构建回放 ELF")
    entry, symbols = check_image(path)
    rel = path.relative_to(ROOT).as_posix()
    if not rel.replace("/", "").replace("-", "").replace("_", "").replace(".", "").isalnum():
        raise ValueError("unsupported OpenOCD image path")
    check_restore_image()
    results = []
    try:
        openocd(["reset halt", f"load_image {rel}", f"verify_image {rel}", f"reg msp {END:#x}",
                 f"resume {entry & ~1:#x}"])
        with connect() as s:
            ap = s.target.selected_core.ap
            if ap.read32(symbols["ready"]) != 0x4b575331:
                raise RuntimeError("SRAM 回放程序未就绪")
            for split in ("test", "valid"):
                for row in report[split]["clips"]:
                    found, = (data / split).glob("*/" + row["file"])
                    with wave.open(str(found), "rb") as w:
                        if w.getparams()[:4] != (1, 2, 16000, 32000):
                            raise ValueError(found)
                        pcm = w.readframes(32000)
                    ap.write_memory_block8(symbols["input_pcm"], pcm)
                    if bytes(ap.read_memory_block8(symbols["input_pcm"], len(pcm))) != pcm:
                        raise RuntimeError("PCM 读回校验失败")
                    offsets = [0]
                    if len(set(row["stream_hits"])) > 1:
                        offsets = range(8)
                    for index in offsets:
                        ap.write32(symbols["offset_samples"], index*160)
                        ap.write32(symbols["command"], 1)
                        deadline = time.monotonic() + 30
                        while ap.read32(symbols["command"]) != 2:
                            if time.monotonic() >= deadline:
                                raise TimeoutError("STM32 回放超时")
                            time.sleep(.025)
                        hit = bool(ap.read32(symbols["clip_hit"]))
                        results.append(dict(split=split, file=found.name, offset_ms=index*10,
                                            expected_keyword=row["positive"], host=row["stream_hits"][index], board=hit))
                    print(split, found.name, [int(r["board"]) for r in results if r["file"] == found.name], flush=True)
    finally:
        try:
            if results:
                (model / "board-replay.json").write_text(json.dumps(results, indent=2), encoding="utf8")
        finally:
            load(sram_only=True)
    print(f"{len(results)} board decisions; host mismatches: {sum(r['host'] != r['board'] for r in results)}")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--model", type=Path, required=True)
    p.add_argument("--data", type=Path, default=DEFAULT_DATA)
    p.add_argument("--run", action="store_true", help="运行已构建的 SRAM 测试后自动恢复助手")
    args = p.parse_args()
    directory = args.model.resolve()
    report = json.loads((directory / "candidate-check.json").read_text(encoding="utf8"))
    if args.run:
        run(directory, args.data, report)
    else:
        build(directory, args.data, report)
