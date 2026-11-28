"""Run the diagnostic SRAM image through ST-LINK SWD. No flash commands."""
from pathlib import Path
import argparse
import os
import struct
import subprocess

root=Path(__file__).resolve().parent
p=argparse.ArgumentParser(description=__doc__)
p.add_argument("--platform",choices=["xiaozhi","xiaozhi-mqtt","xiaozhi-wake","mic-capture"],default="xiaozhi-wake")
platform=p.parse_args().platform
elf=root/"build"/("ram" if platform=="glm" else platform+"-ram")/"voice.elf"
data=elf.read_bytes()
if data[:6]!=b"\x7fELF\x01\x01" or struct.unpack_from("<H",data,18)[0]!=40:
    raise SystemExit("Expected little-endian Arm ELF32")
entry,phoff=struct.unpack_from("<II",data,24)
stride,count=struct.unpack_from("<HH",data,42)
lo,hi=0x20000000,0x20050000
vectors=None
for i in range(count):
    kind,off,vaddr,paddr,filesz,memsz=struct.unpack_from("<6I",data,phoff+i*stride)
    if kind!=1:
        continue
    if not (lo<=vaddr<=vaddr+memsz<=hi and lo<=paddr<=paddr+filesz<=hi and off+filesz<=len(data)):
        raise SystemExit("ELF segment outside F413 SRAM")
    if paddr==lo and filesz>=8:
        vectors=struct.unpack_from("<II",data,off)
if not vectors or vectors[0]!=hi or vectors[1]!=entry or not lo<entry<hi or not entry&1:
    raise SystemExit("Invalid SRAM reset vector")
packages=Path(os.environ.get("PLATFORMIO_PACKAGES_DIR",Path.home()/".platformio/packages"))
ocd=Path(os.environ.get("OPENOCD_DIR",packages/"tool-openocd"))
args=[str(ocd/"bin/openocd"),"-s",str(ocd/"openocd/scripts"),"-c","set WORKAREASIZE 0","-f","board/st_nucleo_f4.cfg"]
for cmd in ("gdb_port disabled","tcl_port disabled","telnet_port disabled","init","reset halt",
            "load_image "+elf.relative_to(root).as_posix(),"verify_image "+elf.relative_to(root).as_posix(),
            "reg msp "+hex(vectors[0]),"resume "+hex(entry&~1),"shutdown"):
    args.extend(["-c",cmd])
subprocess.run(args,cwd=root,check=True)
