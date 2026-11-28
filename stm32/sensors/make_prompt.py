"""Generate the fixed Mandarin shake response locally before building."""
import asyncio
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

import edge_tts

if __name__ == "__main__":
    with TemporaryDirectory() as tmp:
        source = Path(tmp) / "edge.mp3"
        asyncio.run(edge_tts.Communicate("别摇了，让我站稳一下。", "zh-CN-XiaoxiaoNeural").save(str(source)))
        dest = Path(__file__).with_name("shake.mp3")
        converted = dest.with_suffix(".tmp.mp3")
        subprocess.run(["ffmpeg", "-y", "-v", "error", "-i", source, "-map_metadata", "-1",
                        "-ar", "16000", "-ac", "1", "-b:a", "24k", "-write_xing", "0", converted], check=True)
        converted.replace(dest)
