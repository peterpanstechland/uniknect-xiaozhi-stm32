"""Host-side build of bare-metal C + FreeRTOS for the NUCLEO-F413ZH."""
import argparse
import concurrent.futures
import os
from pathlib import Path
import re
import shutil
import json
import subprocess

root = Path(__file__).resolve().parent
p = argparse.ArgumentParser()
p.add_argument("--target", choices=["ram", "flash", "lcd-slot"], default="ram")
p.add_argument("--platform", choices=[ "xiaozhi", "xiaozhi-mqtt", "xiaozhi-wake", "mic-capture"], default="xiaozhi-wake")
p.add_argument("--mandarin-model", type=Path, help="Use the enrolled Mandarin CNN and templates with xiaozhi-wake")
p.add_argument("--sensors", action="store_true", help="Include the UniKnect sensor tools and local shake feedback")
a = p.parse_args()
if a.sensors and (a.platform != "xiaozhi-wake" or a.target != "lcd-slot"):
    p.error("--sensors requires --platform xiaozhi-wake --target lcd-slot")
if a.mandarin_model and (a.platform != "xiaozhi-wake" or a.target == "flash"):
    p.error("--mandarin-model requires xiaozhi-wake and a trial target")
xz = a.platform.startswith("xiaozhi")
capture_only = a.platform == "mic-capture"
if capture_only and a.target != "ram":
    p.error("mic-capture runs in SRAM")
official_lcd = a.target == "lcd-slot"
if official_lcd and a.platform != "xiaozhi-wake":
    p.error("lcd-slot requires --platform xiaozhi-wake")
out = root / "build" / (f"{a.platform}-{a.target}" if xz or capture_only else a.target)
if a.mandarin_model:
    out = root / "build" / f"xiaozhi-mandarin-{a.target}"
if a.sensors:
    out = out.with_name(out.name.replace("-lcd-slot", "-sensors-lcd-slot"))
out.mkdir(parents=True, exist_ok=True)
packages = Path(os.environ.get("PLATFORMIO_PACKAGES_DIR", Path.home()/".platformio/packages"))
pico = packages / "framework-arduinopico"
cmsis = Path(os.environ.get("STM32_CMSIS_DIR", pico/"pico-sdk/lib/btstack/port/stm32-f4discovery-usb/Drivers/CMSIS"))
rtos = Path(os.environ.get("FREERTOS_DIR", pico/"FreeRTOS-Kernel"))
fat = Path(os.environ.get("FATFS_DIR", pico/"pico-sdk/lib/tinyusb/lib/fatfs/source"))
jsmn = Path(os.environ.get("JSMN_DIR", packages/"framework-arduinoespressif32/tools/sdk/esp32/include/json_parser/upstream/jsmn"))
arm = str(Path(os.environ.get("ARM_GCC_BIN", packages/"toolchain-gccarmnoneeabi/bin"))/"arm-none-eabi-")
dev = cmsis/"Device/ST/STM32F4xx"
port = rtos/"portable/GCC/ARM_CM4F"
mbed = Path(os.environ.get("MBEDTLS_DIR", pico/"pico-sdk/lib/mbedtls"))
ca = (root/"xiaozhi/tenclass-root.pem").read_text() if xz else ""
(out/"root_ca.h").write_text("static const char root_ca[] = "+json.dumps(ca)+";\n")
ff = out/"fatfs"
ff.mkdir(exist_ok=True)
for name in ("ff.c","ff.h","diskio.h","ffunicode.c"):
    shutil.copyfile(fat/name, ff/name)
cfg = (fat/"ffconf.h").read_text()
for k,v in {"FF_FS_READONLY":1, "FF_FS_MINIMIZE":3, "FF_USE_LFN":1, "FF_CODE_PAGE":437}.items():
    cfg = re.sub(r"(#define\s+"+k+r"\s+)\d+",lambda m:m[1]+str(v),cfg)
(ff/"ffconf.h").write_text(cfg)
inc = [root,out,dev/"Include",cmsis/"Core/Include",rtos/"include",port,ff,jsmn,mbed/"include"]
flags = ["-mcpu=cortex-m4","-mthumb","-mfpu=fpv4-sp-d16","-mfloat-abi=hard",
         "-Os","-g","-ffunction-sections","-fdata-sections","-DSTM32F413xx","-std=gnu11",
         '-DMBEDTLS_CONFIG_FILE="crypto_config.h"']
if a.mandarin_model:
    for name in ("nihao_xiaozhi.h", "candidate_templates.h"):
        if not (a.mandarin_model / name).is_file():
            p.error(f"missing trained model file {name}")
    inc.append(a.mandarin_model.resolve())
    flags.append("-DVOICE_MANDARIN")
sources = [*root.glob("*.c"), dev/"Source/Templates/gcc/startup_stm32f413xx.s",
           rtos/"tasks.c",rtos/"list.c",rtos/"queue.c",port/"port.c",
           rtos/"portable/MemMang/heap_4.c",ff/"ff.c",ff/"ffunicode.c",
           *[mbed/"library"/name for name in ("sha1.c","base64.c","constant_time.c","platform_util.c")]]
if capture_only:
    inc.append(root/"wake")
    flags.append("-DVOICE_WAKE")
    sources = [root/"board.c", root/"display.c", root/"wake/inmp441.c", root/"wake/custom/capture_main.c",
               dev/"Source/Templates/gcc/startup_stm32f413xx.s", rtos/"tasks.c", rtos/"list.c",
               rtos/"queue.c", port/"port.c", rtos/"portable/MemMang/heap_4.c"]
if xz:
    opus = Path(os.environ.get("OPUS_DIR", root/"build/opus-1.3.1"))
    if not (opus/"opus_sources.mk").exists():
        raise SystemExit("Set OPUS_DIR to the Xiph Opus v1.3.1 source checkout (see xiaozhi/README.md)")
    sources = [s for s in sources if s != root/"session.c"]
    sources.extend((root/"xiaozhi").glob("*.c"))
    sources.append(mbed/"library/sha256.c")
    if a.platform in ("xiaozhi-mqtt", "xiaozhi-wake"):
        flags += ["-DVOICE_XZ_MQTT"]
        sources.append(mbed/"library/aes.c")
    else:
        sources.remove(root/"xiaozhi/mqtt_udp.c")
    if a.platform == "xiaozhi-wake":
        kernels = Path(os.environ.get("KWS_CMSIS_DIR", packages/"framework-cmsis"/"CMSIS"))
        inc += [root/"wake", kernels/"NN/Include", kernels/"DSP/Include"]
        # Legacy q7 kernels match the Arm model's published quantization parameters.
        for kernel in ("arm_convolve_HWC_q7_basic_nonsquare", "arm_depthwise_separable_conv_HWC_q7_nonsquare",
                       "arm_convolve_1x1_HWC_q7_fast_nonsquare", "arm_nn_mat_mult_kernel_q7_q15",
                       "arm_nn_mat_mult_kernel_q7_q15_reordered", "arm_q7_to_q15_no_shift",
                       "arm_q7_to_q15_reordered_no_shift", "arm_relu_q7", "arm_fully_connected_q7"):
            sources.append(next((kernels/"NN/Source").rglob(kernel+".c")))
        sources.extend((root/"wake").glob("*.c"))
        flags += ["-DVOICE_WAKE", "-DARM_MATH_CM4"]
    for name, blocks in [("opus", ["OPUS_SOURCES"]), ("celt", ["CELT_SOURCES"]),
                         ("silk", ["SILK_SOURCES", "SILK_SOURCES_FIXED"])]:
        manifest = (opus/(name+"_sources.mk")).read_text().replace("\\\n", " ")
        for block in blocks:
            files = re.search(r"^"+block+r"\s*=([^\n]+)",manifest,re.M)[1].split()
            sources.extend(opus/f for f in files)
    inc += [opus,opus/"include",opus/"celt",opus/"silk",opus/"silk/fixed"]
    flags += ["-DVOICE_XIAOZHI","-DFIXED_POINT","-DDISABLE_FLOAT_API","-DOPUS_BUILD",
              "-DVAR_ARRAYS","-DHAVE_LRINT","-DHAVE_LRINTF","-DOPUS_ARM_INLINE_EDSP",
              "-DOPUS_ARM_INLINE_MEDIA","-flto"]
extra_libs = []
if a.sensors:
    flags.append("-DVOICE_SENSORS")
    if not (root/"sensors/shake.mp3").is_file():
        p.error("Generate the shake response with python sensors/make_prompt.py first")
    sources.extend((root/"sensors").glob("*.c"))
    asset = out/"shake_asset.S"
    asset.write_text('.section .rodata.shake,"a",%progbits\n.global shake_mp3, shake_mp3_end\n'
                     f'shake_mp3:\n.incbin "{(root/"sensors/shake.mp3").as_posix()}"\nshake_mp3_end:\n')
    sources.append(asset)
if official_lcd:
    from lcd.build_lcd import library
    from lcd.app_request import prepare
    frames = prepare(out)
    request_asset = out/"app_request.S"
    request_asset.write_text('.section .rodata.app_request,"a",%progbits\n.global app_audio,app_audio_end\n'
                             f'app_audio:\n.incbin "{frames.as_posix()}"\napp_audio_end:\n')
    sources.append(request_asset)
    flags.append("-DVOICE_OFFICIAL_LCD")
    extra_libs.append(library(arm,out, mandarin=bool(a.mandarin_model), sensors=a.sensors))

def compile_one(src):
    obj = out/(src.stem+".o")
    warnings=["-Wall","-Wextra","-Werror"] if src.parent in (root,root/"xiaozhi",root/"wake") else []
    # IRQ symbols override weak aliases in the vendor startup assembly.
    local_flags = ["-fno-lto"] if xz and src.name in ("board.c","port.c","inmp441.c") else []
    if a.mandarin_model and src.name in ("model.c", "listener.c"):
        local_flags += ["-O2"]
    if a.platform == "xiaozhi-wake" and src.stem in (
        "arm_nn_mat_mult_kernel_q7_q15_reordered", "arm_depthwise_separable_conv_HWC_q7_nonsquare"
    ):
        local_flags += ["-O2"]
    subprocess.run([arm+"gcc",*flags,*local_flags,*warnings,*["-I"+str(i) for i in inc],"-c",src,"-o",obj],check=True)
    return obj
with concurrent.futures.ThreadPoolExecutor(6) as pool:
    objects=list(pool.map(compile_one,sources))
layout = (0x20000000,0x20004000,0x18000,0x2001c000,0x34000) if a.target=="ram" else (0x08000000,0x08060000,0x120000,0x20000000,0x50000)
symbols = ["-Wl,--defsym,"+k+"="+hex(v) for k,v in zip(("APP_VECT","APP_CODE","APP_CODE_SIZE","APP_DATA","APP_DATA_SIZE"),layout)]
elf=out/"voice.elf"
linker = root/"xiaozhi/ram.ld" if (xz or capture_only) and a.target=="ram" else root/"voice.ld"
if official_lcd:
    linker = root/"lcd/slot.ld"
subprocess.run([arm+"gcc",*flags,*objects,*extra_libs,*symbols,"-T",linker,"-nostartfiles",
                "--specs=nano.specs","--specs=nosys.specs","-Wl,--gc-sections",
                "-Wl,-Map="+str(out/"voice.map"),"-lm","-o",elf],check=True)
subprocess.run([arm+"size",elf],check=True)
print(elf)
