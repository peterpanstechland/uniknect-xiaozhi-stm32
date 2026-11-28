"""Display the ST-LINK serial console and append timestamped events to a UTF-8 log."""
import argparse
from datetime import datetime
from pathlib import Path
import re
import sys

import serial


LOG_PATH = Path(__file__).resolve().parent / "logs" / "voice-live.log"

# Keep the actual wire value visible alongside the explanation.
LABELS = {
    "LTE READY": "4G 数据连接已就绪",
    "PRESS TO TALK": "等待第一次按键，此时还没有 AI 会话",
    "LTE ONLINE / AI WAITING FOR KEY": "4G 已联网，短按屏板五向键开始对话",
    "LTE ONLINE / WAITING FOR WAKE OR KEY": "4G 已联网，等待唤醒词或按键",
    "KEY PRESS": "检测到板上五向键",
    "SERIAL TEST FIXTURE": "电脑触发固定样音测试",
    "AI CONNECT": "开始连接对话服务",
    "XIAOZHI OTA": "正在使用本板身份向小智官方获取接入配置",
    "XZ BOUND / WSS CONFIG RECEIVED": "设备已绑定，已取得小智 WebSocket 配置",
    "XZ WSS UPGRADE OK": "小智官方 WebSocket 已完成握手",
    "XZ BOUND / MQTT CONFIG RECEIVED": "已取得当前绑定设备的小智 MQTT 接入配置",
    "XZ MQTT CONNACK OK": "小智 MQTT 已确认连接",
    "XZ UDP CHANNEL OPEN": "已按小智 hello 下发的参数打开加密语音通道",
    "XZ MQTT PINGRESP": "小智 MQTT 保活响应",
    "XZ MQTT SESSION CLOSED": "对话通道已关闭",
    "XZ STT RECEIVED": "小智已返回语音识别结果",
    "XZ UFS ROTATE": "模组播放文件接近容量上限，准备下一段",
    "XZ REBUFFER / PRESERVE TAIL": "音频余量过低，保留剩余语音并重新缓冲",
    "TLS CONNECTED": "已建立加密连接",
    "WSS UPGRADE OK": "WebSocket 握手成功",
    "SERVER SESSION ID MATCH": "智谱确认仍是同一个会话",
    "SAY YES": "对 INMP441 说 yes 或短按五向键开始对话",
    "SAY NIHAO XIAOZHI": "对 INMP441 说“你好小智”或短按五向键开始对话",
    "KWS MIC / NIHAO XIAOZHI": "实时麦克风识别到“你好小智”",
    "XZ AUTO PLAYBACK DRAINED": "本轮回复已播完，即将继续听下一句",
    "XZ AUTO END REQUEST": "已请求结束连续对话",
    "LISTENING": "现在可以说话",
    "SENDING": "正在上传这一轮录音",
    "RECEIVING": "已发送提问，等待语音回复",
    "AUDIO COMMITTED": "智谱确认收到这一轮语音",
    "RESPONSE START": "智谱开始回复",
    "SPEAKING": "正在播放回复",
    "READY": "AI 会话在线，可以继续按键提问",
    "GLM HEARTBEAT": "收到智谱心跳",
    "RECONNECTING": "正在恢复已开启的对话连接",
}


class BoardLog:
    def __init__(self, stream):
        self.stream = stream

    def write(self, source, message):
        stamp = datetime.now().astimezone().isoformat(timespec="milliseconds")
        label = LABELS.get(message) if source == "STM32" else None
        if source == "STM32" and message.startswith("XZ LATENCY "):
            fields = re.fullmatch(r"XZ LATENCY upload=(\d+) cloud=(\d+) buffer=(\d+) to_play=(\d+) ms", message)
            if fields:
                upload, cloud, buffer, total = (int(value) / 1000 for value in fields.groups())
                label = (f"处理录音到起播 {total:.2f} 秒"
                         f"（读录音及上传 {upload:.2f}，等首包 {cloud:.2f}，板端缓冲 {buffer:.2f}）")
        line = f"{stamp}  [{source}] {message}"
        if label:
            line += f"  |  {label}"
        print(line, flush=True)
        print(line, file=self.stream, flush=True)

    def read(self, console):
        line = console.readline().strip().decode("utf-8", errors="replace")
        if line:
            self.write("STM32", line)
        return line

    def follow(self, console):
        self.write("PC", f"实时监视 {console.port} / 115200。看到 LISTENING 后说话。")
        self.write("PC", f"日志保存至 {LOG_PATH}。关闭此窗口或按 Ctrl+C 释放串口。")
        while True:
            self.read(console)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--console", default="COM4")
    args = ap.parse_args()
    LOG_PATH.parent.mkdir(parents=True, exist_ok=True)
    with LOG_PATH.open("a", encoding="utf-8") as stream:
        log = BoardLog(stream)
        try:
            with serial.Serial(args.console, 115200, timeout=0.25) as console:
                log.follow(console)
        except serial.SerialException as exc:
            log.write("PC", f"无法读取 {args.console}，请检查连接和串口占用。{exc}")
            sys.exit(1)
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
