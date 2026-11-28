# 让小智读取 UniKnect 的传感器

说“你好小智”，等屏幕出现“聆听中”，再问“这块板现在多少度，湿度多少？”小智通过 MQTT 下发 MCP 工具调用。STM32 返回板上的测量值，语音回复继续走原来的 UDP / Opus 通道。温度也显示在彩屏右上方，直接看屏幕就能读数。

| 想问的问题 | 工具视图 | 返回的数据 |
| --- | --- | --- |
| “板子周围多少度？光敏电阻读数多少？” | `environment` | AHT20 环境温度（°C）、相对湿度（%）、样本年龄和光照 ADC（0–4095）。光照未做 lux 标定。 |
| “刚才我摇过它吗？现在三轴读数多少？” | `motion` | LIS2DH12 的 X/Y/Z（mg，含重力）、本次启动以来的摇晃次数、距上次摇晃的秒数。 |
| “GPS 定位了吗？能看到几颗卫星？信号怎么样？” | `gnss` | 定位状态。获得定位后返回 2D/3D、参与定位卫星数和 HDOP；有 GSV 数据时返回单组最大可见星数与最强载噪比（dB-Hz）。 |
| “这块板的经纬度是多少？” | `location` | 只有模组取得有效定位才返回十进制度坐标。普通信号查询省略坐标。 |

`self.board.get_readings` 需要传入上表中的一个 `view`。温湿度约两秒更新一次，超过六秒的旧值显示为 `-- °C`。加速度计量程为 ±4 g，每约 20 ms 取一次样。光敏电阻读 PC5（A5），温湿度和加速度共用 PB8/PB9，S502 拨到 ARDU。

### 摇晃会发生什么

待命时拿起套件，来回轻摇两三下。750 ms 内检测到三次足够大的三轴变化才算一次摇晃，连续两次触发至少间隔五秒。板上播放“别摇了，让我站稳一下”。声音在构建时用 Edge TTS 生成，运行时由 EC200U 从本地存储播放。正在播报小智的回复时，近期的摇晃事件可延后到回复播完处理。动作用本地加速度检测，语音问“我摇过它吗”时小智可读取同一个计数。

### 定位和信号

GNSS 天线接扩展板 J102，LTE 主天线接 J101。定位测试时让 GNSS 天线朝向开阔天空。固件用 `AT+QGPSLOC=2` 查询当前解，`CME 516` 表示尚未获得定位。没有 GSV 载噪比数据时返回 unknown，无法据此判定接收强弱。不同星座的可见星数按 GSV 组统计，避免跨语句重复相加。[移远 EC200U GNSS 应用说明](https://quectel.com/content/uploads/2024/04/Quectel_EC200U_SeriesEG912U-GL_GNSS_Application_Note_V1.2.pdf)

### 构建、运行与回退

在 `stm32` 目录打开 PowerShell。先装好 [LCD 和工具链依赖](../wake/README.md)，确保 `ffmpeg` 在 PATH 中。第一次生成声音需要联网。

```powershell
python -m pip install edge-tts pyelftools
python -X utf8 sensors/make_prompt.py
python -X utf8 build.py --platform xiaozhi-wake --target lcd-slot --sensors
python -X utf8 wake/install_model.py --at COM7
python -X utf8 lcd/load_slot.py --switch sensors-yes
python -X utf8 watch_board.py --console COM4
```

上面的版本用英语 **yes** 唤醒。COM7 和 COM4 是测试机的端口号。已有个人中文模型的设备可跳过英语权重安装，使用下面两条命令加载中文版本。[训练和导出“你好小智”](../wake/custom/README.md)

```powershell
python -X utf8 build.py --platform xiaozhi-wake --target lcd-slot --sensors --mandarin-model build/wake-models/nihao_xiaozhi-supp1
python -X utf8 lcd/load_slot.py --switch sensors
```

加载器备份原 Flash，核对当前资源后更新末尾 512 KiB，并把助手加载到 SRAM。复位会启动原来的固件；再次运行这个助手用 `lcd/load_slot.py --sram-only`。切回上一版中文语音助手用 `lcd/load_slot.py --switch mandarin`，需要保留上一版 ELF。已有资源来自另一份构建时，使用对应的旧 ELF 作为 `--previous-elf`。

串口日志里，`XZ MCP BOARD TOOLS LISTED` 表示平台发来了工具清单请求。一次问答真正读取设备时会出现 `XZ MCP SENSOR CALL environment`、`motion`、`gnss` 或 `location`。摇晃提示音的开始与完成分别记作 `IMU SHAKE / LOCAL FEEDBACK` 和 `IMU SHAKE / PLAY END`。

### 复现实验

2026-11-28 的实板测试中，板上温度控件读回 28.9 °C。待命时向固件注入一次临时测试通知，EC200U 完成了本地 MP3 播放，真实摇晃计数仍为 0。启动时平台请求了工具清单，GNSS 返回 CME 516。要确认一次真人语音问答，可对照问题所选视图的工具调用日志与屏幕字幕。手摇测试应同时看到计数增加以及播放完成回执。

以下命令在 `stm32` 目录运行。回放使用编译好的 Cortex-M4 ELF，给虚拟的模组和加速度计提供测试读数。它检查工具请求与响应、未定位时的报告、位置查询的坐标范围，以及静置、单次倾斜、连续摇晃和冷却时间。彩屏测试检查温度出现和旧值清除后的像素。

```powershell
python -m pip install unicorn==2.1.4 pyelftools pillow
python -X utf8 sensors/check_mcp.py --elf build/xiaozhi-wake-sensors-lcd-slot/voice.elf
python -X utf8 lcd/check_lcd.py --elf build/xiaozhi-wake-sensors-lcd-slot/voice.elf
```
