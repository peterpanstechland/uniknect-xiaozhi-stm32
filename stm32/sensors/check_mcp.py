"""Replay platform MCP requests through the linked Cortex-M firmware using fixture modem responses."""
import argparse
import json
from pathlib import Path
import struct
import sys

from elftools.elf.elffile import ELFFile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/"build/kws-emulator"))
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import UC_CPU_ARM_CORTEX_M4, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_PC, UC_ARM_REG_LR


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--elf",type=Path,default=ROOT/"build/xiaozhi-wake-sensors-lcd-slot/voice.elf")
    args=parser.parse_args()
    cpu=Uc(UC_ARCH_ARM,UC_MODE_THUMB | UC_MODE_MCLASS)
    cpu.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
    for address,size in [(0x20000000,0x50000),(0x08100000,0x80000),(0x21000000,0x11000)]:
        cpu.mem_map(address,size)
    with args.elf.open("rb") as stream:
        elf=ELFFile(stream)
        for seg in elf.iter_segments():
            if seg["p_type"]=="PT_LOAD" and seg["p_filesz"]:
                cpu.mem_write(seg["p_vaddr"],seg.data())
        symbols={s.name:s["st_value"] for s in elf.get_section_by_name(".symtab").iter_symbols() if s["st_value"]}
    def addr(prefix):
        return next(v for k,v in symbols.items() if k.split(".")[0]==prefix)
    def cstring(ptr):
        return bytes(cpu.mem_read(ptr,1500)).split(b"\0",1)[0].decode()
    def stub(name,callback=None):
        a=addr(name)&~1
        cpu.mem_write(a,b"\x70\x47") # bx lr
        if callback:
            cpu.hook_add(UC_HOOK_CODE,lambda *_: callback(),begin=a,end=a)
    messages=[]
    pending=[]
    modem={}
    def send_cmd():
        pending[:]=modem[cstring(cpu.reg_read(UC_ARM_REG_R0))]
    def read_line():
        assert pending
        line=pending.pop(0).encode()+b"\0"
        assert len(line)<=cpu.reg_read(UC_ARM_REG_R1)
        cpu.mem_write(cpu.reg_read(UC_ARM_REG_R0),line)
        cpu.reg_write(UC_ARM_REG_R0,1)
    def publish():
        messages.append(json.loads(cstring(cpu.reg_read(UC_ARM_REG_R0))))
        cpu.reg_write(UC_ARM_REG_R0,1)
    stub("send_cmd",send_cmd)
    stub("get_line",read_line)
    stub("xz_mqtt_publish",publish)
    stub("log_line")
    tick=10000
    stub("now_ms",lambda:cpu.reg_write(UC_ARM_REG_R0,tick))
    for fn in ("vPortEnterCritical","vPortExitCritical"):
        if fn in symbols: stub(fn)
    cpu.mem_write(addr("data"),struct.pack("<6i4I2?2x",281,492,1193,0,20,998,9800,9995,2,7000,True,True))
    cpu.mem_write(addr("engine"),b"\1")
    cpu.mem_write(addr("nmea"),b"\1")
    cpu.mem_write(addr("session"),b"test-session\0")
    def call(function,argument):
        cpu.reg_write(UC_ARM_REG_R0,argument)
        cpu.reg_write(UC_ARM_REG_SP,0x2100fff8)
        cpu.reg_write(UC_ARM_REG_LR,0x21000801)
        cpu.emu_start(addr(function)|1,0x21000800,count=2_000_000)
        assert cpu.reg_read(UC_ARM_REG_PC)==0x21000800
        return cpu.reg_read(UC_ARM_REG_R0)
    def request(method,params):
        payload={"jsonrpc":"2.0","id":7,"method":method,"params":params}
        body=json.dumps({"type":"mcp","session_id":"test-session","payload":payload}).encode()+b"\0"
        ptr=addr("payload")
        cpu.mem_write(ptr,body)
        messages.clear()
        assert call("speaker_rpc",ptr) and len(messages)==1
        response=messages[0]
        assert response["session_id"]=="test-session" and response["payload"]["id"]==7
        return response["payload"]
    def read(view):
        return request("tools/call",{"name":"self.board.get_readings","arguments":{"view":view}})
    def contents(view):
        return read(view)["result"]["content"][0]["text"]
    tools=request("tools/list",{})["result"]["tools"]
    assert {t["name"] for t in tools}=={"self.board.get_readings","self.audio_speaker.set_volume","self.divination.get_draw"}
    draw_tool={"name":"self.divination.get_draw","arguments":{}}
    assert "error" in request("tools/call",draw_tool)
    cpu.mem_write(addr("page"),b"\x05")  # APP_READING
    cpu.mem_write(addr("app"),struct.pack("<I",3))
    cpu.mem_write(addr("result"),"圣杯 · 一平一凸".encode()+b"\0")
    draw=request("tools/call",draw_tool)["result"]["content"][0]["text"]
    assert "圣杯 · 一平一凸" in draw and "民俗掷筊" in draw
    cpu.mem_write(addr("page"),b"\0")
    assert "28.1 C" in contents("environment") and "1193/4095" in contents("environment")
    assert "shakes=2" in contents("motion")
    assert "error" in read("invalid")
    modem['AT+QGPSGNMEA="GSV"']=['+QGPSGNMEA: $GPGSV,1,1,02,01,55,101,32,02,34,254,37*00',"OK"]
    modem["AT+QGPSLOC=2"]=["+CME ERROR: 516"]
    value=contents("gnss")
    assert "no position fix" in value and "CN0_dBHz=37" in value
    modem["AT+QGPSLOC=2"]=["+QGPSLOC: 120000.0,1.00000,2.00000,0.9,42.0,3,0,0,0,010100,08","OK"]
    assert "fix=3D" in contents("gnss") and "1.00000" not in contents("gnss")
    assert "latitude=1.00000 longitude=2.00000" in contents("location")
    print("PASS: MCP list/call, environment, motion, unsupported view, searching, GSV signal, fix and coordinate scoping")
    # Replay raw LIS2DH12 samples through the compiled sensor polling and gesture code.
    cpu.mem_write(addr("data"),bytes(44))
    cpu.mem_write(addr("lis_ready"),b"\1")
    cpu.mem_write(addr("climate_due"),struct.pack("<I",tick+60000))
    def accelerometer():
        assert cpu.reg_read(UC_ARM_REG_R0)==0x19
        cpu.mem_write(cpu.reg_read(UC_ARM_REG_R3),struct.pack("<3h",x_mg*8,0,1000*8))
        cpu.reg_write(UC_ARM_REG_R0,1)
    stub("transfer",accelerometer)
    x_mg=0
    def trajectory(levels):
        nonlocal tick,x_mg
        for x_mg in levels:
            tick+=80
            call("sensors_poll",1193)
    trajectory([0,10,-12,14,900,890,886])
    assert not call("sensors_take_shake",1200)
    trajectory([880]*10+[-900,900,-900])
    assert call("sensors_take_shake",1200) and not call("sensors_take_shake",1200)
    trajectory([900,-900]*4)
    assert not call("sensors_take_shake",1200)
    print("PASS: stationary noise and a single tilt rejected, repeated shakes trigger once with cooldown")

if __name__=="__main__":
    main()
