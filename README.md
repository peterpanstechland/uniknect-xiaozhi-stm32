# UniKnect 小智桌面语音助手

把 NUCLEO-F413ZH、EC200U 和一只 INMP441 做成能对话、能读传感器的小智终端。语音采集、唤醒判断、Opus 编解码、彩屏和传感器都由 STM32 上的 C / FreeRTOS 固件运行。EC200U 提供 4G、GNSS 和喇叭播放。固化后的演示版上电会从 Flash 自动装入 SRAM，外出只需供电及可用的 4G 网络。

开机时设备先联网并建立 MQTT 控制连接。说唤醒词或按五向键中键后，屏幕显示“聆听中”，可以直接提问。小智通过 UDP 收发语音，一轮回复播完会接着听。上、下拨键调音量，监听时按中键结束对话。英语版唤醒词是 **yes**。中文版本的 **你好小智** 可用自己的录音训练。

| 入口 | 内容 |
| --- | --- |
| [接线与官方彩屏](stm32/wake/README.md) | INMP441 插针位置、彩屏方向、表情字幕和唤醒调试 |
| [设备传感器和摇晃反馈](stm32/sensors/README.md) | 查询温湿度、光照、加速度、GNSS，运行本地提示音 |
| [训练中文唤醒词](stm32/wake/custom/README.md) | 采集、增强、训练、留出样本回放与加载 |
| [小智平台协议和实板记录](stm32/xiaozhi/README.md) | 从早期按键版到 MQTT + UDP，查延时和平台回执 |

## 五向键应用

天线朝上、五向键在屏幕下方时，**待命时右拨打开菜单**。上下拨选择，按下中键进入，左拨返回。菜单里的右拨不执行操作。待命时中键启动对话，上下拨调音量。

五向键接 PC1。依次按上、右、下、左和中键，在实板上测得 12 位 ADC 读数分别为 90、3405、2062、744、1315，松开为 4095。对话字幕按 128×160 屏幕的实际字宽换行，长句自动翻页。应用解读时顶部保留本次结果，正文接替动画显示。

| 应用 | 玩法 |
| --- | --- |
| 摇签 | 进入后轻摇套件，或按中键。签筒晃动后显示签号和签文。在这个页面摇动会抽签。|
| 塔罗 | 中键翻牌，从 22 张大阿卡纳抽一张并确定正逆位。|
| 星座 | 上下选择自己的星座，中键确认。星图亮起后显示星座和本次抽到的反思主题。|
| 圣杯 | 心中想一个问题，中键掷出两片筊杯。落地后一平一凸为圣杯，两个平面朝上为笑杯，两个凸面朝上为阴杯。小智根据这次的朝向和杯象解读。|

结果在 STM32 上生成。屏幕显示结果后，设备自动打开小智的 UDP 语音通道，发送一句预先合成的普通话请求。小智通过 MCP 调用 `self.divination.get_draw`，取回屏幕上的结果和这项玩法的专用提示词。用户无需再喊唤醒词。云端生成的解读会显示字幕并通过喇叭播放。若解读失败，按中键可重试同一个结果。

串口日志依次显示 `APP RESULT`、`APP PROMPT SENT`、`APP DRAW TOOL CALLED`、`APP INTERPRETATION` 和 `APP READING COMPLETE`，可核对抽取、发起请求、平台取走结果、收到字幕和播完这五步。

## 硬件接线

三层板通过 Arduino 排针叠接。S502 拨 ARDU，J308 短接 1–3、2–4，STM32 通过 USART6 与 EC200U 通信。J101 接 LTE 主天线，J102 接适配的 GNSS 天线，J402 接套件喇叭。INMP441 的 SD、SCK、WS 分别接 PB15、PB13、PB12，VDD 接 3V3，L/R 与 GND 接地。外接麦克风负责本地唤醒和连续对话。

## 从源码构建

默认路径采用 Windows + PlatformIO 的 Arm 工具链。环境变量 `ARM_GCC_BIN`、`OPENOCD_DIR` 指向 Arm GCC 的 bin 目录及 OpenOCD 包目录。`STM32_CMSIS_DIR` 指向带 F413 启动汇编与 Core 的 CMSIS 树，`FREERTOS_DIR` 指向含 `portable/GCC/ARM_CM4F` 的内核，`FATFS_DIR`、`JSMN_DIR`、`MBEDTLS_DIR` 分别指向 FatFs 源码、jsmn 头文件和 Mbed TLS 源码目录。唤醒算法用 CMSIS 5 的 q7 内核（`KWS_CMSIS_DIR` 指向含 NN 与 DSP 的 CMSIS 目录）。

下面的命令从仓库根目录运行，需要 Git、Python 和 PATH 中的 FFmpeg。仓库只保存源码、文本配置及文档。固定版本的上游依赖、英语权重和合成提示音在本机准备。彩屏版在构建时使用 Windows 已安装的普通话桌面语音生成抽签工具的固定请求。也可将 `XZ_APP_REQUEST_WAV` 指向朗读“请调用抽签结果工具，按设备返回的提示解读”的 WAV 文件。

```powershell
python -m pip install pillow pyelftools pyserial edge-tts
python -X utf8 stm32/prepare_assets.py
python -X utf8 stm32/sensors/make_prompt.py
python -X utf8 stm32/build.py --platform xiaozhi-wake --target lcd-slot --sensors
python -X utf8 stm32/wake/install_model.py --at COM7
python -X utf8 stm32/lcd/load_slot.py --switch sensors-yes
python -X utf8 stm32/watch_board.py --console COM4
```

COM4 是本次实板的 ST-LINK 日志口，COM7 是 EC200U 直连 PC 时的 AT 口。按实际枚举替换。首次使用小智需根据平台下发的激活码绑定设备。加载器先备份 Flash，只更新已识别或空白的末尾 512 KiB 资源区，随后校验完整 Flash 并启动 SRAM 程序。重启后可用 `stm32/lcd/load_slot.py --sram-only` 恢复助手。

### 固化到演示板

先保存当前板上彩屏版本对应的 ELF。下列命令从仓库根目录运行，两个参数分别指向要安装的版本和当前资源区对应的版本。

```powershell
python -X utf8 stm32/lcd/standalone.py --install <新版ELF路径> --previous-elf <原彩屏ELF路径>
```

安装器适用于本项目的 1.5 MiB NUCLEO-F413ZH 布局。它逐字节验证两段预留地址为空白，把已验证的可执行镜像分存到 0x08030000 和 0x080E9000 起的空间。它保留原用户文件系统与 MicroPython 主程序，写入上电复制程序，最后切换复位向量。每次复位都会从 Flash 恢复完整程序。

安装前的整片镜像保存在本机 `stm32/build/flash/before-demo-*.bin`。保留它和同名的 `.installed.sha256` 文件。要恢复原启动方式，执行 `python -X utf8 stm32/lcd/standalone.py --restore <备份bin路径>`。恢复工具先核对备份摘要和当前已安装镜像。更新独立演示版时先恢复，再安装新版。

## 实板验证

2026-11-28，在 NUCLEO-F413ZH 的调试口注入等效五向键操作，实板依次抽到「第 3 签 · 松间听风」「女祭司 · 正位」「金牛座 · 耐心」「圣杯 · 一平一凸」。四轮均收到了小智对本轮结果的工具调用、对应语音字幕和 EC200U 播放完成回执。掷筊这一轮从设备发起请求到喇叭起播约 4.5 秒，播放期间有一次约 2.7 秒的重新缓冲。显示回归另覆盖了两片筊杯的四种朝向组合。

2026-11-28，传感器版在 4G 联网后收到小智的 MCP 工具清单请求。一次待命采样读到 28.0 °C、48.1 %RH、光照 1089/4095，三轴加速度为 528、−140、856 mg。GNSS 成功启动，当时尚未定位，未取得载噪比。语音版在同一块板上从唤醒命中到进入聆听测得 385 ms，此耗时从本地识别命中开始计算。

上游资源和协议见 [小智 ESP32](https://github.com/78/xiaozhi-esp32)、[小智字库](https://github.com/78/xiaozhi-fonts)、[Arm ML-KWS-for-MCU](https://github.com/ARM-software/ML-KWS-for-MCU)、[LVGL](https://github.com/lvgl/lvgl) 与 [Opus](https://github.com/xiph/opus)。第三方资源适用各自许可证。
