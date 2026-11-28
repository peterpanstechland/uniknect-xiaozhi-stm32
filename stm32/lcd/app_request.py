"""Build the fixed speech turn that asks XiaoZhi to fetch the on-device draw."""
import base64
import hashlib
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

TEXT = "请调用抽签结果工具，按设备返回的提示解读。"


def opus_packets(data):
    start = 0
    packet = bytearray()
    while start < len(data):
        if data[start:start+4] != b"OggS":
            raise ValueError("Invalid Ogg capture")
        count = data[start+26]
        sizes = data[start+27:start+27+count]
        start += 27+count
        for size in sizes:
            packet.extend(data[start:start+size])
            start += size
            if size < 255:
                if not packet.startswith((b"OpusHead", b"OpusTags")):
                    if len(packet) != 90:
                        raise ValueError("Expected a 60 ms 12 kbps CBR Opus packet")
                    yield bytes(packet)
                packet.clear()
    if packet:
        raise ValueError("Truncated last Opus packet")


def prepare(out):
    dest = out / "app-request.frames"
    supplied = os.environ.get("XZ_APP_REQUEST_WAV")
    digest = hashlib.sha256(Path(__file__).read_bytes())
    if supplied:
        digest.update(Path(supplied).read_bytes())
    marker = dest.with_suffix(".sha256")
    if dest.is_file() and marker.is_file() and marker.read_text() == digest.hexdigest():
        return dest
    with TemporaryDirectory(dir=out) as tmp:
        wav = Path(supplied) if supplied else Path(tmp) / "request.wav"
        if not supplied:
            # PowerShell's encoded command preserves the Chinese phrase on every Windows code page.
            script = """
Add-Type -AssemblyName System.Speech
$speaker = New-Object System.Speech.Synthesis.SpeechSynthesizer
$speaker.SelectVoiceByHints('NotSet','NotSet',0,[Globalization.CultureInfo]::GetCultureInfo('zh-CN'))
if ($speaker.Voice.Culture.Name -ne 'zh-CN') { throw 'Install a Mandarin voice or set XZ_APP_REQUEST_WAV' }
$speaker.Rate = 2
$speaker.SetOutputToWaveFile($env:XZ_SYNTH_DEST)
$speaker.Speak($env:XZ_SYNTH_TEXT)
$speaker.Dispose()
"""
            subprocess.run(["powershell", "-NoProfile", "-EncodedCommand",
                            base64.b64encode(("$ErrorActionPreference='Stop'\n"+script).encode("utf-16le")).decode()],
                           env={**os.environ, "XZ_SYNTH_DEST": str(wav), "XZ_SYNTH_TEXT": TEXT}, check=True)
        audio = Path(tmp) / "request.opus"
        subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-i", wav, "-ar", "16000", "-ac", "1",
                        "-c:a", "libopus", "-application", "voip", "-b:a", "12k", "-vbr", "off",
                        "-frame_duration", "60", audio], check=True)
        frames = b"".join(opus_packets(audio.read_bytes()))
        if not 900 <= len(frames) <= 9900:
            raise ValueError(f"Unexpected device request length: {len(frames)} bytes")
        dest.write_bytes(frames)
        marker.write_text(digest.hexdigest())
    return dest
