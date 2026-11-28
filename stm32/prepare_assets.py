"""Prepare pinned XiaoZhi build dependencies and Arm's reference English model."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess
import sys
from urllib.request import urlopen

from lcd.build_lcd import FONTS, PINS
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
REPOS = {"lvgl": "lvgl/lvgl", "xiaozhi-fonts": "78/xiaozhi-fonts", "xiaozhi-upstream": "78/xiaozhi-esp32"}
ARM_SHA = "8151349b110f4d1c194c085fcc5b3535bdf7ce4a"
MODEL_HASH = "fda8eee71517609cc9827fa99a44b73d8d807bbc4213771db73f0289f09f0198"

def checkout(path, repo, sha):
    if not path.exists():
        path.parent.mkdir(parents=True,exist_ok=True)
        with TemporaryDirectory(dir=path.parent) as temporary:
            stage=Path(temporary)/"source"
            subprocess.run(["git","init","-q",stage],check=True)
            subprocess.run(["git","-C",stage,"fetch","--depth=1","https://github.com/"+repo+".git",sha],check=True)
            subprocess.run(["git","-C",stage,"checkout","-q","--detach","FETCH_HEAD"],check=True)
            stage.rename(path)
    if subprocess.check_output(["git","-C",path,"rev-parse","HEAD"],text=True).strip() != sha:
        raise SystemExit(f"Expected {sha} in {path}. Use a separate checkout for local changes.")

def pack_model(header):
    arrays = re.findall(r"#define\s+\w+\s+\{([^{}]+)\}",header)
    values = [int(item) for array in arrays for item in array.strip().rstrip(",").split(",")]
    data = bytes(value % 256 for value in values)
    if len(arrays)!=20 or hashlib.sha256(data).hexdigest()!=MODEL_HASH:
        raise ValueError("Unexpected upstream English model")
    (ROOT/"wake/arm-dscnn-s.bin").write_bytes(data)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model-header",type=Path,help="Use an already downloaded ds_cnn_weights.h")
    args=parser.parse_args()
    for path,sha in PINS.items():
        checkout(path,REPOS[path.name],sha)
    checkout(BUILD/"opus-1.3.1","xiph/opus","e85ed7726db5d677c9c0677298ea0cb9c65bdd23")
    if args.model_header:
        header=args.model_header.read_text()
    else:
        url=f"https://raw.githubusercontent.com/ARM-software/ML-KWS-for-MCU/{ARM_SHA}/Deployment/Source/NN/DS_CNN/ds_cnn_weights.h"
        with urlopen(url,timeout=30) as response:
            header=response.read().decode("ascii")
    pack_model(header)
    subprocess.run([sys.executable,ROOT/"wake/pack_emoji.py",FONTS/"png/noto-color-emoji_32",ROOT/"wake/official_emoji.h"],check=True)
