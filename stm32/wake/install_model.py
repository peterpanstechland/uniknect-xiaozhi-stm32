"""Install the pretrained DS-CNN-S binary in the EC200U project file, with readback."""
import argparse
import hashlib
from pathlib import Path
import sys
import serial

root = Path(__file__).resolve().parent
sys.path.insert(0, str(root.parent / "xiaozhi"))
from stage_counting_prompt import stage

def install(port):
    data = (root / "arm-dscnn-s.bin").read_bytes()
    if hashlib.sha256(data).hexdigest() != "fda8eee71517609cc9827fa99a44b73d8d807bbc4213771db73f0289f09f0198":
        raise ValueError("Invalid Arm DS-CNN-S model")
    stage(port, data, "UFS:kw_fda8eee7.bin")
    print(f"Verified {len(data)} model bytes in UFS:kw_fda8eee7.bin", flush=True)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--at", default="COM7")
    args = parser.parse_args()
    with serial.Serial(args.at, 115200, timeout=1, write_timeout=6) as device:
        install(device)
