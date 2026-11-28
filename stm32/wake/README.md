# INMP441 本地语音唤醒与小智连续对话

开机见到 **待命** 后，对圆形 INMP441 说英语 **yes**，或短按五向键。STM32 每 300 ms 用 DS-CNN 分类一次，连续三次将语音判为 yes 且每次得分至少 96/128 后，串口打印 `LOCAL VOICE WAKE`，设备打开小智 MQTT＋UDP 语音会话。看到 **聆听中** 就可以说第一句。INMP441 以 16 kHz 采音，STM32 每 60 ms 编一帧 Opus，经 EC200U 的 4G 网络发送。固件使用小智的 `listen/start`、`mode=auto`，由服务端断句。[小智监听协议](https://github.com/78/xiaozhi-esp32/blob/main/main/protocols/protocol.cc)

**说话中** 时从 J402 喇叭播放回复。再次显示 **聆听中** 时可以直接接下一句。日志中的 `XZ AUTO SESSION 1 LISTEN 1/2/3` 表示同一个会话的连续监听轮次。设备等本地播放完毕才开启麦克风，以免把自己的播报送回小智。听取问题时短按中键可结束对话。服务端结束会话、连续静音约 30 秒，或单次监听满 120 秒时，设备回到待命。唤醒模型装载失败时可用中键开始。[小智自动对话状态机](https://github.com/78/xiaozhi-esp32/blob/main/main/application.cc)

### 彩屏和喇叭

官方 LCD 构建使用小智默认经典布局的 `LcdDisplay::SetupUI`、`SetChatMessage` 和 LVGL 9.5.0。五向键朝上时，顶部是状态，中部是表情，底部字幕随 `stt.text` 和 `tts.sentence_start.text` 更新。使用官方 14 像素常用汉字库及 21 张 Noto Color Emoji。[官方界面固定版本](https://github.com/78/xiaozhi-esp32/blob/9f0dafb2b802bcefcda95ade15c1da41d1f91e27/main/display/lcd_display.cc#L905) · [小智字库与表情](https://github.com/78/xiaozhi-fonts/tree/d45dbc64052d57048f20ab1770074172ce9eb53b)

上推五向键增大喇叭音量，下推减小，中键控制对话。音量变更时，顶部临时显示模组读回的百分比。串口输入 `VOL+` 或 `VOL-`，日志以 `SPEAKER VOLUME 3/5` 显示实际档位。

从仓库根目录执行以下命令。依赖仓库放在 `stm32/build` 下的小智固件、字体与 LVGL 目录中，目录名和提交号见 [构建入口](../lcd/build_lcd.py)。构建需要原有 ARM 工具链和 Pillow。加载与验证需要 pyelftools。

```powershell
python stm32/build.py --platform xiaozhi-wake --target lcd-slot
python stm32/lcd/check_lcd.py
python stm32/lcd/load_slot.py
```

原启动固件继续使用原地址。显示代码、字库、图片和共享只读常量使用 STM32 末尾 512 KiB，语音程序从 SRAM 启动。加载器先读完整 Flash，只有这段为空或与当前镜像完全一致才继续。首次写后校验整个 Flash，复位后可用相同的 ELF 再执行加载命令。双轮测试用 `check_conversation.py --console COM4 --official-lcd --check-volume`。

## 接线和加载

先断电，从正面看最底层白色 Nucleo，让 ST-LINK 的 USB 口朝上。右上方有一组 2×10 的黑色双排母座 CN7。靠板中央的一列从上往下编号为 1、3、5、7；旁边的 Arduino 列从 2、4、6、8 开始，可用 SDA、AREF、GND 定位。扩展板挡住视线时，可在断电时先取下叠板确认位置。VDD 接 3V3，GND 和 L/R 都接地。[ST 正面定位图 13](https://www.st.com/resource/en/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf#page=35) · [INMP441 数据手册](https://product.tdk.com/system/files/dam/doc/product/sw_piezo/mic/mems-mic/data_sheet/inmp441.pdf)

| INMP441 | CN7 靠板中央的一列 | 同一行靠板边的一孔，用于定位 | 若 CN7 被挡住且 CN12 已装排针，可改接 |
| --- | --- | --- | --- |
| SD | 第 2 孔，CN7-3 / PB15 | SDA / D14 | CN12-26 |
| SCK / BCLK | 第 3 孔，CN7-5 / PB13 | AREF | CN12-30 |
| WS / LRCLK | 第 4 孔，CN7-7 / PB12 | GND | CN12-16 |

[ST 手册图 13（CN7 正面排针）](https://www.st.com/resource/en/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf#page=35)

从背面接线时，让 ST-LINK 在上、网口在下。左上安装孔右下方是 CN7 的两列银色针脚，靠板中央的右列从上往下依次为留空、SD、SCK、WS。从针脚焊点根部数，板边印着 PB 名称的两列金色空孔属于 CN12。背面右上方为 CN8 电源排针，靠右板边的一列从上数第 4 针接 VDD（3V3），第 5 针为 5V，第 6、7 针分别接 GND 和 L/R。

CN12 上列出的三个位置与 CN7 对应脚分别连到同一个 MCU 引脚。底板只留空焊孔时，普通杜邦线应使用已装的 CN7 母座。[ST 表 16 与 CN7 偶数列](https://www.st.com/resource/en/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf#page=51) · [ST 表 21 的 CN12 编号](https://www.st.com/resource/en/user_manual/um1974-stm32-nucleo144-boards-mb1137-stmicroelectronics.pdf#page=70)

在仓库根目录执行。需要基础小智构建环境及 CMSIS 5 的旧版 q7 NN 内核，本机使用 PlatformIO `framework-cmsis 2.50700.210515`。其他安装位置可通过 `KWS_CMSIS_DIR` 指定含 NN 和 DSP 的 CMSIS 目录。权重通过 EC200U USB AT 口一次写入并读回校验；应用通过 ST-LINK 加载到 SRAM。COM 编号以实际枚举为准，复位后需重新加载 SRAM 应用。

```powershell
python stm32/build.py --platform xiaozhi-wake
python stm32/wake/install_model.py --at COM7
python stm32/run_ram.py --platform xiaozhi-wake
python stm32/watch_board.py --console COM4
```

## 模型和验证

使用 Arm 公开的 Speech Commands DS-CNN-S，输出 silence、unknown 和十个英语词。在本机运行 prepare_assets.py 后生成的 `arm-dscnn-s.bin` 是官方 `ds_cnn_weights.h` 中 20 个 q7 数组按声明顺序拼接的 22,604 个字节，SHA-256 为 `fda8eee71517609cc9827fa99a44b73d8d807bbc4213771db73f0289f09f0198`，授权见 ARM-LICENSE。分类器从 16 kHz 单声道音频计算 40 ms 窗、20 ms 步长的 10 维 MFCC，再用最近 49 帧做推理。每 300 ms 判定一次，连续三次 yes 得分均达到 96/128 才触发。权重和中间结果在待机期间复用 Opus 的 48,000 字节工作区。[Arm 固定版本权重及量化参数](https://github.com/ARM-software/ML-KWS-for-MCU/tree/8151349b110f4d1c194c085fcc5b3535bdf7ce4a/Deployment/Source/NN/DS_CNN) · [训练对应的 MFCC 实现](https://github.com/ARM-software/ML-KWS-for-MCU/blob/8151349b110f4d1c194c085fcc5b3535bdf7ce4a/Deployment/Source/MFCC/mfcc.cpp)

电脑上用 `python stm32/wake/check_elf.py` 可运行同一 ELF 的 Cortex-M4 指令。依赖 unicorn 2.1.4、pyelftools 和 pyserial。测试取公开 WAV 并核对 SHA-256，验证 yes、no、噪声和静音。用 --weather-wav 指定本地的 16 kHz 单声道 WAV 可另测中文反例“今天天气怎么样”的三个起始位置，再把模拟 I²S 左右声道数据送入固件的 DMA 中断处理函数。模拟器中的毫秒值不代表硬件耗时。[公开测试样音](https://github.com/tensorflow/tflite-micro/tree/main/tensorflow/lite/micro/examples/micro_speech/testdata)

2026-11-28 的 ELF 回归中，英语 yes 触发，no、静音及一段噪声均未触发；将 yes 的模拟采样放入右声道时保持 IDLE，放入左声道时产生 WAKE_TALK。实际触发距离、现场误唤醒率和端到端耗时取决于实板拾音，以上样例不能给出这些指标。

实板固定样音回归使用 `python stm32/wake/check_wake.py --at COM7 --console COM4`。它逐个上传临时 PCM 文件，验证模型的接受和拒绝结果；命中后验证首次连接和录音，删除试录，改发预置算术问题，核对小智回答“七”和播放完成。现场拾音另用人声测试。串口每十秒打印 `KWS I2S`，其中 rate 为设备统计的采样率，peak 为左声道峰值，nonzero 为非零采样数，overruns 为环形缓冲溢出次数。持续接近 16 kHz 而 peak 和 nonzero 总是零时，检查 SD、供电和 L/R。

双轮协议回归使用 `python stm32/wake/check_conversation.py --console COM4`。先关闭占用 COM4 的串口监视器。脚本加载 SRAM 固件，经串口触发一次对话。两轮都把预置算术题及其后的静音送入实时编码器，由小智自动断句，检查两次回复包含“七”、播放完成、同一会话进入第三轮监听。最后发送 END 并确认本地唤醒重新就绪。这个测试覆盖编码、网络、播放和状态切换。现场拾音可在正常对话时查看 `XZ MIC` 的峰值、发送帧数和跳过的采样数。
自定义中文唤醒词的实板录音、训练及 C 模型导出步骤见[训练“你好小智”](custom/README.md)。
