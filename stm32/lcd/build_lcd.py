"""Build the pinned XiaoZhi classic layout against actual LVGL for Cortex-M4."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import hashlib
import json
import os
import subprocess

HERE = Path(__file__).resolve().parent
BUILD = Path(os.environ.get("XZ_LCD_DEPS_DIR", HERE.parent / "build"))
LVGL = BUILD / "lvgl"
FONTS = BUILD / "xiaozhi-fonts"
UPSTREAM = BUILD / "xiaozhi-upstream"
PINS = {LVGL: "85aa60d18b3d5e5588d7b247abf90198f07c8a63",
        FONTS: "d45dbc64052d57048f20ab1770074172ce9eb53b",
        UPSTREAM: "9f0dafb2b802bcefcda95ade15c1da41d1f91e27"}


def prepare_sources(out):
    for path, revision in PINS.items():
        if subprocess.check_output(["git", "-C", path, "rev-parse", "HEAD"], text=True).strip() != revision:
            raise ValueError(f"Use {revision} in {path}")
    lcd = (UPSTREAM / "main/display/lcd_display.cc").read_text(encoding="utf8")
    start = lcd.index("void LcdDisplay::SetupUI()", lcd.index("#else\nvoid LcdDisplay::SetupUI()"))
    end = lcd.index("void LcdDisplay::SetPreviewImage", start)
    chat = lcd.index("void LcdDisplay::SetChatMessage", end)
    last = lcd.index("void LcdDisplay::RemoveChatMessage", chat)
    (out / "upstream_layout.inc").write_text(lcd[start:end] + lcd[chat:last], encoding="utf8")
    lang = json.loads((UPSTREAM / "main/assets/locales/zh-CN/language.json").read_text(encoding="utf8"))["strings"]
    keys = ("INITIALIZING", "BATTERY_NEED_CHARGE", "STANDBY", "CONNECTING", "LISTENING",
            "SPEAKING", "REGISTERING_NETWORK", "SERVER_ERROR", "WAKE_WORD_HINT")
    (out / "official_strings.h").write_text("namespace Lang { namespace Strings {\n" +
        "".join(f"constexpr auto {key} = {json.dumps(lang[key], ensure_ascii=False)};\n" for key in keys)
        + "}}\n", encoding="utf8")
    # Embed the upstream PNG pixels with alpha, so that the light theme is exact.
    from PIL import Image
    files = sorted((FONTS / "png/noto-color-emoji_32").glob("*.png"))
    if len(files) != 21:
        raise ValueError("Missing official 32 px emoji assets")
    data = bytearray()
    for path in files:
        with Image.open(path) as image:
            assert image.size == (32,31)
            indexed = image.convert("RGBA").quantize(colors=256, method=Image.Quantize.FASTOCTREE)
            palette = indexed.getpalette("RGBA")
            for i in range(0,1024,4):
                r,g,b,a = palette[i:i+4] if i<len(palette) else (0,0,0,0)
                data.extend((b,g,r,a))
            data.extend(indexed.tobytes())
    (out / "art.bin").write_bytes(data)
    common = FONTS / "cbin/font_noto_sans_common_14_1.bin"
    (out / "art_names.h").write_text("static const char *const names[] = {" +
        ", ".join(json.dumps(p.stem) for p in files) + "};\n")
    (out / "assets.S").write_text('.section .rodata.lcd_assets,"a",%progbits\n' +
        "".join(f'.balign 4\n.global {sym}\n{sym}:\n.incbin "{p.as_posix()}"\n'
                for sym,p in (("official_faces", out / "art.bin"), ("official_common_font", common))))


def library(arm, out, *, mandarin=False, sensors=False):
    prepare_sources(out)
    src = LVGL / "src"
    units = [src / "lv_init.c", *src.joinpath("draw").glob("*.c")]
    for folder in ("core","display","indev","layouts","misc","stdlib","tick","osal","themes",
                   "draw/sw","draw/convert","draw/img","draw/nanovg","libs/bin_decoder","font/fmt_txt",
                   "widgets/label","widgets/image"):
        units.extend(src.joinpath(folder).rglob("*.c"))
    units += list(src.joinpath("font").glob("lv_font.c")) + [src / "font/lv_font_montserrat_14.c"]
    units += [FONTS/"src"/n for n in ("font_material_symbols_14_1.c","font_material_symbols_30_4.c","cbin_font.c")]
    units += [out / "assets.S", HERE / "classic.cc", HERE / "oracle_ui.cc", HERE / "captions.cc"]
    objdir = out / "lcd-objects"
    objdir.mkdir(exist_ok=True)
    flags = ["-mcpu=cortex-m4","-mthumb","-mfpu=fpv4-sp-d16","-mfloat-abi=hard","-Os","-g",
             "-ffunction-sections","-fdata-sections","-DLV_CONF_INCLUDE_SIMPLE",
             *["-I"+str(p) for p in (HERE, out, LVGL, FONTS/"include")]]
    cfgtime = max((HERE/"lv_conf.h").stat().st_mtime, Path(__file__).stat().st_mtime)
    if mandarin:
        flags.append("-DVOICE_MANDARIN")
    if sensors:
        flags.append("-DVOICE_SENSORS")
    def compile_unit(p):
        obj = objdir / (p.stem+"-"+hashlib.sha1(str(p).encode()).hexdigest()[:7]+".o")
        if not obj.exists() or obj.stat().st_mtime < max(p.stat().st_mtime,cfgtime) or p.suffix==".cc":
            compiler, options = ("g++",["-std=gnu++17","-fno-exceptions","-fno-rtti","-fno-threadsafe-statics"]) if p.suffix==".cc" else ("gcc",[])
            subprocess.run([arm+compiler,*flags,*options,"-c",p,"-o",obj],check=True)
        return obj
    with ThreadPoolExecutor(min(8,os.cpu_count() or 2)) as pool:
        objs = list(pool.map(compile_unit, dict.fromkeys(units)))
    rsp = objdir / "objects.rsp"
    rsp.write_text("\n".join('"'+p.as_posix()+'"' for p in objs))
    archive = out / "libofficial_lcd.a"
    subprocess.run([arm+"ar","rcs",archive,"@"+str(rsp)],check=True)
    return archive
