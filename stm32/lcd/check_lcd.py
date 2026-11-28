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
    return cpu.reg_read(UC_ARM_REG_R0)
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
assert ImageChops.difference(screens[1],screens[2]).crop((0,100,128,160)).getbbox()
preview=Image.new("RGB",(392,160),"#cccccc")
for i,im in enumerate(screens): preview.paste(im,(132*i,0))
preview.resize((784,320),Image.Resampling.NEAREST).save(out/"official-lcd.png")
print("PASS: classic upstream LVGL, full-screen RGB565 flush, different user/TTS subtitles and emotion")

def check_pages(submit):
    global tick
    chunks=("天地之间有风有雨，慢慢走也能看清眼前的路。"*4,"灯亮以后再走下一步。")
    displayed=[]
    def watch(u,addr,size,data):
        ptr=u.reg_read(UC_ARM_REG_R1)
        if ptr:
            raw=bytes(u.mem_read(ptr,256)).split(b"\0",1)[0]
            if raw:
                value=raw.decode()
                lines=value.splitlines()
                plain="".join(lines)
                if plain in "".join(chunks):
                    assert all(not line.startswith(("，","。")) for line in lines)
                    displayed.append(plain)
    setter=sym["lv_label_set_text"]&~1
    hook=cpu.hook_add(UC_HOOK_CODE,watch,begin=setter,end=setter)
    try:
        submit(chunks[0]); refresh()
        first=panel.copy()
        submit(chunks[1]); refresh()
        assert len(displayed)==1 and displayed[0]!=chunks[0], "First page was clipped or replaced too early"
        tick+=15000; refresh()
        second=panel.copy()
        for _ in range(10): tick+=15000; refresh()
        assert "".join(displayed)=="".join(chunks), "Lost, repeated, or split UTF-8 text"
        assert ImageChops.difference(first,second).getbbox()
        return first,second
    finally:
        cpu.hook_del(hook)

call("display_chat","user","请解读")
chat_pages=check_pages(lambda text: call("display_chat","assistant",text))
if "oracle_input" in sym:
    # Actions match voice.h. Exercise the same controller as the five-way switch.
    right,left,down,up,interpret=12,13,14,15,16
    ok=2
    def key(action,shake=False,online=True):
        return call("oracle_input",action,int(shake),int(online))
    rng=sym["random_word"]&~1
    cpu.mem_write(rng,b"\x70\x47")
    random_value=7
    cpu.hook_add(UC_HOOK_CODE,lambda *_:cpu.reg_write(UC_ARM_REG_R0,random_value),begin=rng,end=rng)
    def state(): return call("oracle_page_now")
    # PC1 readings captured with antennas above the display and the key below.
    assert [call("nav_key",adc) for adc in (90,3405,2062,744,1315,4095,381)]==[2,5,3,4,1,0,6]
    key(right); refresh()
    assert state()==1
    key(right); assert state()==1
    views=[panel.copy()]
    result_ptr=next(value for name,value in sym.items() if name.partition(".")[0]=="result")
    for app in range(4):
        if app: key(down)
        key(ok)
        if app==2: key(up)  # choose Pisces from Aries by wrapping
        refresh()
        assert state()==2
        key(0 if app==0 else ok,shake=app==0)
        assert state()==3
        refresh(); a=panel.copy()
        key(0); refresh()
        assert ImageChops.difference(a,panel).crop((16,25,112,81)).getbbox(), f"Static artwork for app {app}"
        tick+=1600
        key(0); refresh()
        assert state()==4
        views.append(panel.copy())
        tick+=700
        assert key(0,online=False)==0 and state()==4
        assert key(0)==interpret and key(0)==0
        if app==3:
            reading_pages=check_pages(lambda text: call("oracle_caption",text))
        call("oracle_finished",0)
        original=bytes(cpu.mem_read(result_ptr,80))
        key(ok); tick+=700
        assert key(0)==interpret and bytes(cpu.mem_read(result_ptr,80))==original
        call("oracle_finished",1)
        key(left); assert state()==1
    outcomes=[]
    for random_value,name in enumerate(("阴杯","圣杯","圣杯","笑杯")):
        key(ok); key(ok); tick+=1600; key(0); refresh()
        text=bytes(cpu.mem_read(result_ptr,80)).split(b"\0")[0].decode()
        assert state()==4 and text.startswith(name)
        outcomes.append(panel.crop((16,25,112,81)).tobytes())
        key(left)
    assert len(set(outcomes))==4, "Both cup faces should match the draw, including the two mixed orders"
    key(left); refresh(); assert state()==0
    gallery=Image.new("RGB",(128*len(views),160))
    for i,img in enumerate(views): gallery.paste(img,(128*i,0))
    gallery.resize((gallery.width*2,320),Image.Resampling.NEAREST).save(out/"apps-preview.png")
    subtitles=Image.new("RGB",(512,160))
    for i,img in enumerate((*chat_pages,*reading_pages)): subtitles.paste(img,(i*128,0))
    subtitles.resize((1024,320),Image.Resampling.NEAREST).save(out/"wrapped-subtitles.png")
    print("PASS: five measured ADC directions, center-only confirmation, full multi-page chat and app subtitles")
    print("PASS: four animations, five-way navigation, shake draw, zodiac wrap, offline result, single submit and same-result retry")
