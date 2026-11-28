"""Load the voice assistant in SRAM and manage its final 512 KiB resource slot."""
from pathlib import Path
import argparse
from tempfile import TemporaryDirectory
import hashlib
import os
import struct
import subprocess
from elftools.elf.elffile import ELFFile

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build/xiaozhi-wake-lcd-slot"
IMAGES = {"yes": OUT/"voice.elf", "mandarin": ROOT/"build/xiaozhi-mandarin-lcd-slot/voice.elf"}
IMAGES.update({"sensors": ROOT/"build/xiaozhi-mandarin-sensors-lcd-slot/voice.elf",
               "sensors-yes": ROOT/"build/xiaozhi-wake-sensors-lcd-slot/voice.elf"})
RAM, RAM_END = 0x20000000, 0x20050000
FLASH, SLOT, END = 0x08000000, 0x08100000, 0x08180000


def openocd(commands, flash_workarea=False):
    packages = Path(os.environ.get("PLATFORMIO_PACKAGES_DIR",Path.home()/".platformio/packages"))
    tool = Path(os.environ.get("OPENOCD_DIR", packages/"tool-openocd"))
    args = [tool/"bin/openocd","-s",tool/"openocd/scripts","-c",
            "set WORKAREASIZE 0x4000" if flash_workarea else "set WORKAREASIZE 0","-f","board/st_nucleo_f4.cfg"]
    for cmd in ["gdb_port disabled","tcl_port disabled","telnet_port disabled","init",*commands,"shutdown"]:
        args += ["-c",cmd]
    subprocess.run(args,cwd=ROOT,check=True)


def read_image(path):
    with path.open("rb") as src:
        elf=ELFFile(src)
        if elf["e_machine"]!="EM_ARM" or not elf.little_endian: raise ValueError("Invalid ARM ELF")
        readonly=elf.get_section_by_name(".lcd")
        if readonly["sh_addr"]!=SLOT or readonly["sh_flags"]&1: raise ValueError("Invalid LCD section")
        assets=readonly.data()
        if not 0<len(assets)<=END-SLOT: raise ValueError("LCD slot overflow")
        blocks=[]
        for s in elf.iter_segments():
            if s["p_type"]!="PT_LOAD": continue
            addr=s["p_paddr"]
            if addr==SLOT and s.data()==assets: continue
            if not RAM<=addr<=addr+s["p_memsz"]<=RAM_END or s["p_vaddr"]!=addr:
                raise ValueError("Unexpected loadable segment")
            if s["p_filesz"]: blocks.append((addr,s.data()))
        start,entry=struct.unpack_from("<II",dict(blocks)[RAM])
        if start!=RAM_END or entry!=elf["e_entry"] or not RAM<entry<RAM_END or not entry&1:
            raise ValueError("Invalid SRAM vector")
    return assets, blocks, start, entry


def slot_bytes(assets):
    return assets.ljust(END-SLOT, b'\xff')


def preserve(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        with path.open("xb") as f:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
    if path.read_bytes() != data:
        raise OSError(f"Backup verification failed: {path}")


def load(*, sram_only=False, switch=None, previous_elf=None):
    if sram_only and switch:
        raise ValueError("Flash replacement cannot be requested in SRAM-only mode")
    paths = dict(IMAGES)
    if previous_elf is not None:
        if not switch:
            raise ValueError("A previous build is only used with an explicit switch")
        paths["previous"] = previous_elf
    images = {label: read_image(path) for label, path in paths.items() if path.is_file()}
    with TemporaryDirectory(dir=ROOT/"build") as tmp:
        tmp=Path(tmp)
        def name(basename): return (tmp/basename).relative_to(ROOT).as_posix()
        before=tmp/"before.bin"
        openocd([f"dump_image {name('before.bin')} {FLASH:#x} {END-FLASH:#x}"])
        original=before.read_bytes()
        if len(original)!=END-FLASH: raise OSError("Incomplete backup")
        existing=original[SLOT-FLASH:]
        installed = next((k for k, img in images.items() if slot_bytes(img[0]) == existing), None)
        target = switch or installed or "yes"
        image = images[target]
        expected = slot_bytes(image[0])
        prefix = original[:SLOT-FLASH]
        print(f"Boot region SHA256: {hashlib.sha256(prefix).hexdigest()}", flush=True)

        def start_sram(img):
            _, blocks, start, entry = img
            commands = ["reset halt"]
            for addr, data in blocks:
                basename = f"ram-{addr:08x}.bin"
                (tmp/basename).write_bytes(data)
                commands += [f"load_image {name(basename)} {addr:#x} bin", f"verify_image {name(basename)} {addr:#x} bin"]
            openocd([*commands, f"reg msp {start:#x}", f"resume {entry&~1:#x}"])

        def program(contents, erase):
            (tmp/"slot.bin").write_bytes(contents)
            commands = ["reset halt", f"verify_image {name('boot.bin')} {FLASH:#x} bin"]
            if erase:
                commands.append(f"flash erase_address {SLOT:#x} {END-SLOT:#x}")
            commands.extend([f"flash write_bank 0 {name('slot.bin')} {SLOT-FLASH:#x}",
                             f"dump_image {name('after.bin')} {FLASH:#x} {END-FLASH:#x}"])
            openocd(commands, flash_workarea=True)
            if (tmp/"after.bin").read_bytes() != prefix + slot_bytes(contents):
                raise OSError("Full Flash readback mismatch")

        if existing == expected:
            start_sram(image)
        else:
            if sram_only or (installed is None and existing != b'\xff'*(END-SLOT)):
                raise ValueError("Unknown installed slot; stopped before programming")
            if installed is not None and not switch:
                raise ValueError("An explicit switch is required to replace an occupied slot")
            backup = ROOT/"build/flash"/("before-lcd-"+hashlib.sha256(original).hexdigest()[:12]+".bin")
            preserve(backup, original)
            if installed:
                preserve(backup.with_suffix(".elf"), paths[installed].read_bytes())
            print(f"Verified whole-device backup: {backup}", flush=True)
            (tmp/"boot.bin").write_bytes(prefix)
            openocd([f"dump_image {name('recheck.bin')} {FLASH:#x} {END-FLASH:#x}"])
            if (tmp/"recheck.bin").read_bytes() != original:
                raise OSError("On-device Flash changed during backup; cancelled before programming")
            try:
                program(image[0], erase=installed is not None)
                start_sram(image)
            except (OSError, subprocess.CalledProcessError):
                if installed:
                    print(f"Restoring verified {installed} image from backup", flush=True)
                    program(existing, erase=True)
                    start_sram(images[installed])
                raise
        print(f"{target}: verified {len(image[0])} slot bytes and SRAM image; boot region verified", flush=True)


if __name__=="__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sram-only", action="store_true", help="Load the assistant matching the current Flash slot without writing Flash")
    mode.add_argument("--switch", choices=IMAGES, help="Back up and replace a recognized LCD slot, then start its assistant")
    parser.add_argument("--previous-elf", type=Path, help="Also recognize this previous build after a rebuild; its complete padded slot must match the device")
    load(**vars(parser.parse_args()))
