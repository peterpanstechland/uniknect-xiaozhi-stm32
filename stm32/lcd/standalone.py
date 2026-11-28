"""Install or restore a cold-bootable demo on the UniKnect NUCLEO-F413ZH."""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

from load_slot import FLASH, END, RAM, ROOT, SLOT, openocd, preserve, read_image, slot_bytes

BOOT = FLASH + 0x1000
PART1, PART2 = FLASH + 0x30000, FLASH + 0xe9000
FIRST_SIZE = 0x10000
SECTORS = [0,0x4000,0x8000,0xc000,0x10000,*range(0x20000, END-FLASH+1,0x20000)]


def plan(before, elf, previous, tmp):
    assets, blocks, _, _ = read_image(elf)
    if len(before)!=END-FLASH or struct.unpack_from("<I",before,4)[0]!=0x08060119:
        raise ValueError("Expected the original UniKnect MicroPython reset vector")
    if before[SLOT-FLASH:] not in (slot_bytes(read_image(previous)[0]),slot_bytes(assets)):
        raise ValueError("Existing display slot does not match the supplied build")
    if len(blocks)!=1 or blocks[0][0]!=RAM:
        raise ValueError("Expected one contiguous vector, code and initialized data segment in SRAM")
    payload=blocks[0][1]
    payload=payload.ljust((len(payload)+3)&~3,b"\0")
    first,second=payload[:FIRST_SIZE],payload[FIRST_SIZE:]
    if len(second)>SLOT-PART2:
        raise ValueError("Assistant is too large for the two free Flash ranges")
    packages=Path(os.environ.get("PLATFORMIO_PACKAGES_DIR",Path.home()/".platformio/packages"))
    arm=str(Path(os.environ.get("ARM_GCC_BIN",packages/"toolchain-gccarmnoneeabi/bin"))/"arm-none-eabi-")
    args=[f"-D{name}={value:#x}" for name,value in
          (("PART1",PART1),("PART1_END",PART1+len(first)),("PART2",PART2),("PART2_END",PART2+len(second)))]
    subprocess.run([arm+"gcc","-mcpu=cortex-m4","-mthumb","-nostdlib","-Wl,-e,demo_boot",
                    f"-Wl,-Ttext={BOOT:#x}",*args,Path(__file__).with_name("demo_boot.S"),"-o",tmp/"boot.elf"],check=True)
    subprocess.run([arm+"objcopy","-j",".text","-O","binary",tmp/"boot.elf",tmp/"boot.bin"],check=True)
    stub=(tmp/"boot.bin").read_bytes()
    if not 0<len(stub)<=0x1000: raise ValueError("Unexpected boot stub size")
    after=bytearray(before)
    for address,data in ((BOOT,stub),(PART1,first),(PART2,second)):
        i=address-FLASH
        if before[i:i+len(data)]!=b"\xff"*len(data):
            raise ValueError(f"Storage at {address:#x} is occupied")
        after[i:i+len(data)]=data
    after[SLOT-FLASH:]=slot_bytes(assets)
    struct.pack_into("<I",after,4,BOOT|1)
    return bytes(after)


def write_changed(before,after,tmp):
    def file(name,data):
        p=tmp/name
        p.write_bytes(data)
        return p.relative_to(ROOT).as_posix()
    commands=["halt"]
    sectors=list(zip(SECTORS,SECTORS[1:]))
    # Boot switches only after the payload and all GUI resources have been verified.
    for start,end in sectors[1:]+sectors[:1]:
        old,new=before[start:end],after[start:end]
        if old==new: continue
        delta=[i for i,(a,b) in enumerate(zip(old,new)) if a!=b]
        lo,hi=delta[0]&~3,(delta[-1]+4)&~3
        if old[lo:hi]!=b"\xff"*(hi-lo):
            commands.append(f"flash erase_address {FLASH+start:#x} {end-start:#x}")
            lo,hi=0,end-start
        data=file(f"sector-{start:x}.bin",new[lo:hi])
        commands.extend([f"flash write_bank 0 {data} {start+lo:#x}",
                         f"verify_image {data} {FLASH+start+lo:#x} bin"])
    readback=(tmp/"readback.bin").relative_to(ROOT).as_posix()
    commands.append(f"dump_image {readback} {FLASH:#x} {END-FLASH:#x}")
    openocd(commands,flash_workarea=True)
    if (tmp/"readback.bin").read_bytes()!=after:
        raise OSError("Full Flash readback differs from the planned image")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    mode=parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--install",type=Path,metavar="ELF")
    mode.add_argument("--restore",type=Path,metavar="BACKUP")
    parser.add_argument("--previous-elf",type=Path)
    args=parser.parse_args()
    if args.install and not args.previous_elf: parser.error("--install requires --previous-elf")
    output=ROOT/"build"/"flash"
    output.mkdir(parents=True,exist_ok=True)
    with TemporaryDirectory(dir=output) as work:
        tmp=Path(work)
        def snapshot():
            path=tmp/"live.bin"
            openocd([f"dump_image {path.relative_to(ROOT).as_posix()} {FLASH:#x} {END-FLASH:#x}"])
            data=path.read_bytes()
            if len(data)!=END-FLASH: raise ValueError("Incomplete snapshot")
            return data
        before=snapshot()
        if args.restore:
            after=args.restore.read_bytes()
            if len(after)!=len(before) or args.restore.stem!="before-demo-"+hashlib.sha256(after).hexdigest()[:16]:
                raise ValueError("Invalid restore backup or checksum")
            record=args.restore.with_suffix(".installed.sha256").read_text().strip()
            if hashlib.sha256(before).hexdigest()!=record: raise ValueError("Installed image has changed")
        else:
            after=plan(before,args.install,args.previous_elf,tmp)
            backup=output/("before-demo-"+hashlib.sha256(before).hexdigest()[:16]+".bin")
            preserve(backup,before)
            backup.with_suffix(".installed.sha256").write_text(hashlib.sha256(after).hexdigest()+"\n")
            print("Verified recovery backup:",backup,flush=True)
        check=tmp/"expected-before.bin"
        check.write_bytes(before)
        openocd(["reset halt",f"verify_image {check.relative_to(ROOT).as_posix()} {FLASH:#x} bin"])
        try:
            write_changed(before,after,tmp)
        except (OSError,subprocess.CalledProcessError):
            current=snapshot()
            if current!=before: write_changed(current,before,tmp)
            openocd(["reset run"])
            raise
        openocd(["reset run"])
        print("Full Flash verified. Hardware reset released; no SRAM upload.",flush=True)

if __name__=="__main__":
    main()
