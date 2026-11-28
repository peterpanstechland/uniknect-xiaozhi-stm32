"""Run the firmware's compiled M4 MFCC, CMSIS-NN and wake decision on public PCM."""
import sys
import struct
import argparse
import json
import wave
from pathlib import Path
from elftools.elf.elffile import ELFFile
from check_wake import root, sample

sys.path.insert(0,str(root/"build/kws-emulator"))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M4, UC_ARM_REG_C1_C0_2, UC_ARM_REG_SP,
                               UC_ARM_REG_LR, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_PC)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf", type=Path, default=root/"build/xiaozhi-wake-ram/voice.elf")
    parser.add_argument("--mandarin-report", type=Path, help="Check the Mandarin listener against its held-out PCM decisions")
    parser.add_argument("--data", type=Path, default=root/"build/wake-data/nihao_xiaozhi-reviewed")
    parser.add_argument("--weather-wav", type=Path, help="Optional local 16 kHz mono Chinese weather question for false-positive testing")
    args = parser.parse_args()
    machine = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    machine.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
    machine.reg_write(UC_ARM_REG_C1_C0_2, 0xf << 20)
    machine.mem_map(0x20000000,0x50000)
    machine.mem_map(0x08100000,0x80000)
    with args.elf.open("rb") as f:
        elf = ELFFile(f)
        for segment in elf.iter_segments():
            if segment["p_type"] == "PT_LOAD" and segment["p_filesz"]:
                machine.mem_write(segment["p_vaddr"], segment.data())
        symbols = {s.name:s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
    # The local regression supplies a stack and a PCM block outside device SRAM.
    # Only the UART output is stubbed. The neural kernels and decision run verbatim.
    scratch = 0x21000000
    machine.mem_map(scratch,0x10000)
    done = scratch + 0x800
    log = symbols["log_line"] & ~1
    machine.mem_write(log,b"\x70\x47")
    messages = []
    def capture(uc, addr, size, user):
        messages.append(bytes(uc.mem_read(uc.reg_read(UC_ARM_REG_R0),110)).split(b"\0",1)[0].decode())
    machine.hook_add(UC_HOOK_CODE,capture,begin=log,end=log)
    def call(name, first=0, second=0):
        machine.reg_write(UC_ARM_REG_SP,scratch+0xfff8)
        machine.reg_write(UC_ARM_REG_LR,done|1)
        machine.reg_write(UC_ARM_REG_R0,first)
        machine.reg_write(UC_ARM_REG_R1,second)
        machine.emu_start(symbols[name]|1,done,count=20000000)
        if machine.reg_read(UC_ARM_REG_PC) != done:
            raise RuntimeError(f"{name} failed to return")
        return machine.reg_read(UC_ARM_REG_R0)
    if args.mandarin_report:
        rows = json.loads(args.mandarin_report.read_text(encoding="utf8"))["test"]["clips"]
        fixtures = []
        for row in rows:
            path, = (args.data/"test").glob("*/" + row["file"])
            with wave.open(str(path)) as wav:
                if wav.getparams()[:4] != (1,2,16000,32000):
                    raise ValueError(path)
                pcm = wav.readframes(32000)
            fixtures.append((path.name, bytes(64000)+pcm+bytes(32000), 0, 9 if row["stream_hits"][0] else 0))
        fixtures.append(("former yes keyword", bytes(64000)+sample("yes")+bytes(32000), 0, 0))
        check_dma(machine, symbols, call, fixtures)
        return
    workspace = next(address for name,address in symbols.items() if name.startswith("codec.lto_priv.") or name=="codec")
    machine.mem_write(workspace,(Path(__file__).parent/"arm-dscnn-s.bin").read_bytes())
    call("wake_model_init")
    examples = [("silence", bytes(32000), 15)] + [(word, sample(word), 15) for word in ("no","noise","yes")]
    if args.weather_wav:
        with wave.open(str(args.weather_wav)) as wav:
            assert wav.getparams()[:3] == (1,2,16000)
            weather = wav.readframes(wav.getnframes())
        examples += [("weather", weather, lead) for lead in (15, 20, 25)]
    for word, pcm_data, lead in examples:
        call("reset_window")
        audio = bytes(640*lead) + pcm_data + bytes(640*25)
        hits = 0
        messages.clear()
        for pos in range(0,len(audio),640):
            machine.mem_write(scratch,audio[pos:pos+640].ljust(640,b"\0"))
            hits += bool(call("feed",scratch,1))
        print(f"{word}: {hits} positive decisions. {' | '.join(messages)}",flush=True)
        if bool(hits) != (word == "yes"):
            raise AssertionError(f"Unexpected wake result for {word}")

    check_dma(machine, symbols, call, [(word, bytes(9600)+sample(word)+bytes(12800), channel, expected)
                                    for word, channel, expected in (("no",0,0),("yes",1,0),("yes",0,9))])


def check_dma(machine, symbols, call, fixtures):
    # Drive the firmware's real DMA ISR with I2S halfwords. Emulate clock-ready
    # and DMA IRQ flags; there is no real microphone, UART, scheduler or LTE here.
    machine.mem_map(0x40000000,0x30000)
    machine.mem_map(0xe000e000,0x2000)
    machine.mem_write(0x40023800,struct.pack("<I",1<<27))
    machine.mem_write(symbols["next_action"] & ~1,b"\x00\x20\x70\x47")  # no physical key
    initial = [(addr, bytes(machine.mem_read(addr, size))) for addr, size in
               ((0x20000000,0x50000), (0x40000000,0x30000), (0xe000e000,0x2000))]
    for word, audio, channel, expected in fixtures:
        for addr, contents in initial:
            machine.mem_write(addr, contents)
        call("listen_loaded_model")
        dma = struct.unpack("<I",machine.mem_read(0x40026064,4))[0]  # DMA1 S3M0AR
        assert 0x20000000 <= dma < 0x20050000
        result = 0
        for index, pos in enumerate(range(0,len(audio),256)):
            block = bytearray(128*8)
            for i,(pcm,) in enumerate(struct.iter_unpack("<h",audio[pos:pos+256].ljust(256,b"\0"))):
                value = (pcm<<13) & 0xffffffff
                struct.pack_into("<HH",block,i*8+channel*4,value>>16,value&65535)
            half = index%2
            machine.mem_write(dma+1024*half,bytes(block))
            machine.mem_write(0x40026000,struct.pack("<I",1<<(26+half)))
            call("DMA1_Stream3_IRQHandler")
            result = call("wake_wait",0)
            if result: break
        if result != expected: raise AssertionError((word,channel,result,expected))
        print(f"I2S {'left' if channel==0 else 'right'} {word}: {'WAKE_TALK' if result else 'IDLE'}",flush=True)

if __name__ == "__main__":
    main()
