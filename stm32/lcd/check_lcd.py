"""Render the linked Cortex-M4 LVGL widget tree through the real ST7735 flush boundary."""
from pathlib import Path
import argparse
import struct
import sys
from PIL import Image, ImageChops
from elftools.elf.elffile import ELFFile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(root/"build/kws-emulator"))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_CPU_ARM_CORTEX_M4, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR, UC_ARM_REG_PC,
                               UC_ARM_REG_C1_C0_2, UC_ARM_REG_FPEXC)

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument("--elf",type=Path,default=root/"build/xiaozhi-wake-lcd-slot/voice.elf")
args=parser.parse_args()
out=args.elf.parent
cpu=Uc(UC_ARCH_ARM,UC_MODE_THUMB|UC_MODE_MCLASS)
cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
for base,size in [(0x08100000,0x80000),(0x20000000,0x50000),(0x21000000,0x10000)]:
    cpu.mem_map(base,size)
cpu.reg_write(UC_ARM_REG_C1_C0_2,0xf<<20)
cpu.reg_write(UC_ARM_REG_FPEXC,1<<30)
with args.elf.open("rb") as f:
    elf=ELFFile(f)
    for seg in elf.iter_segments():
        if seg["p_type"]=="PT_LOAD": cpu.mem_write(seg["p_vaddr"],seg.data())
    sym={s.name:s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols()}
panel=Image.new("RGB",(128,160),"magenta")
tick=1000
regs=(UC_ARM_REG_R0,UC_ARM_REG_R1,UC_ARM_REG_R2,UC_ARM_REG_R3)
def flush(u,addr,size,data):
    x,y,w,h=[u.reg_read(r) for r in regs]
    assert 0<=x<x+w<=128 and 0<=y<y+h<=160
    ptr=struct.unpack("<I",u.mem_read(u.reg_read(UC_ARM_REG_SP),4))[0]
    chunk=Image.new("RGB",(w,h))
    chunk.putdata([((c>>11)*255//31,(c>>5&63)*255//63,(c&31)*255//31)
                   for c, in struct.iter_unpack("<H",u.mem_read(ptr,w*h*2))])
    panel.paste(chunk,(x,y))
def clock(u,addr,size,data): u.reg_write(UC_ARM_REG_R0,tick)
stubs=[("lcd_board_start",None),("lcd_board_write",flush),("now_ms",clock),("log_line",None)]
if "sensors_show_temperature" in sym:
    stubs.append(("sensors_show_temperature",None))
for fn,cb in stubs:
    addr=sym[fn]&~1
    cpu.mem_write(addr,b"\x70\x47")
    if cb: cpu.hook_add(UC_HOOK_CODE,cb,begin=addr,end=addr)
def call(fn,*args):
    for i,arg in enumerate(args):
        if isinstance(arg,str):
            p=0x21001000+1024*i
            cpu.mem_write(p,arg.encode()+b"\0")
            arg=p
        cpu.reg_write(regs[i],arg)
    cpu.reg_write(UC_ARM_REG_SP,0x2100fff8)
    cpu.reg_write(UC_ARM_REG_LR,0x21000801)
    cpu.emu_start(sym[fn]|1,0x21000800,count=20_000_000)
    if cpu.reg_read(UC_ARM_REG_PC)!=0x21000800:
        raise RuntimeError(f"{fn} stopped at {cpu.reg_read(UC_ARM_REG_PC):#x}")
def refresh():
    global tick
    tick+=100
    call("display_service")
screens=[]
call("official_status","LTE READY")
if "display_temperature" in sym:
    refresh()
    region=(38,22,128,50)
    missing=panel.crop(region)
    call("display_temperature",1,280)
    refresh()
    shown=panel.crop(region)
    assert ImageChops.difference(shown,missing).getbbox(), "No temperature pixels rendered"
    call("display_temperature",0,0)
    refresh()
    assert not ImageChops.difference(panel.crop(region),missing).getbbox(), "Stale temperature remained"
    call("display_temperature",1,280)
    print("PASS: temperature widget rendered 28.0 C and cleared a stale value")
for state in ("SAY YES","LISTENING","SPEAKING"):
    call("official_status",state)
    if state=="LISTENING": call("display_chat","user","三加四等于几？")
    if state=="SPEAKING":
        call("display_chat","assistant","三加四等于七。")
        call("display_emotion","happy")
    refresh()
    assert (255,0,255) not in panel.getdata()
    screens.append(panel.copy())
assert ImageChops.difference(screens[1],screens[2]).crop((0,45,128,108)).getbbox()
assert ImageChops.difference(screens[1],screens[2]).crop((0,126,128,160)).getbbox()
preview=Image.new("RGB",(392,160),"#cccccc")
for i,im in enumerate(screens): preview.paste(im,(132*i,0))
preview.resize((784,320),Image.Resampling.NEAREST).save(out/"official-lcd.png")
print("PASS: classic upstream LVGL, full-screen RGB565 flush, different user/TTS subtitles and emotion")
