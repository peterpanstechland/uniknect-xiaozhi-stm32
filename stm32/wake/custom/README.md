# 训练“你好小智”

训练在电脑上进行。中文试用版在 STM32 上持续处理 INMP441 的声音。4G 联网后，助手取得小智配置并建立 MQTT 控制连接。串口出现 `XZ MQTT CONNACK OK` 后才进入唤醒待命。待命期间持续保活，听到“你好小智”或按下五向键时再打开 UDP 语音通道。

看一次唤醒的延时，可以在串口日志中对照三个时间点。`KWS MIC / NIHAO XIAOZHI` 表示本地已认出唤醒词，`XZ UDP CHANNEL OPEN` 表示语音通道已打开，第一条 `LISTENING` 表示可以提问。从第一个时间点到第三个是命中后的等待时间。统计行里的 `infer` 只计单次模型与模板判定用时。

## 加载中文试用版

保留原版 LVGL 彩屏。从仓库根目录运行以下命令。首次从英语版切换时，加载器先保存完整 Flash 和原版 ELF，再核对板上已有内容。它更新末尾 512 KiB 的资源，通过 ST-LINK 从 SRAM 启动助手，并逐字节核对原启动区。

```powershell
python -X utf8 stm32/build.py --platform xiaozhi-wake --target lcd-slot --mandarin-model stm32/build/wake-models/nihao_xiaozhi-supp1
python -X utf8 stm32/lcd/load_slot.py --switch mandarin
```

断电或按 RESET 后会启动原固件。要再次运行试用版，用 `python -X utf8 stm32/lcd/load_slot.py --sram-only`。该命令根据已安装的屏幕资源选择中、英文助手，只重载 SRAM。要主动切回英语版，使用同一加载器的 `--switch yes`。

## 第一批录音

保持 ST-LINK 数据线连接，等屏幕显示“待命”，双击同目录的 **录制你好小智.cmd**。工具通过 ST-LINK 临时在 SRAM 运行本地采样程序。以电脑窗口为准，先按回车，看到 **【正在录音】** 就用平时的语速说一次“你好小智”。两秒后电脑会回放这条录音。听清从“你”到“智”四个字后按回车保存，漏字按 R 重录，按 P 可以再听一遍。下一条有单独的开始提示。第一批默认十条。

新录音保存在 `stm32/build/wake-data/nihao_xiaozhi-reviewed/train/nihao_xiaozhi/`。早期未经回放的录音保存在同级的 `nihao_xiaozhi/`。默认训练使用新目录。程序通过 ST-LINK 读取 STM32 已采集的单声道 PCM，保存为 16 kHz、16 位 WAV。正常结束或在提示处按 Ctrl+C 会恢复语音助手。若强制关窗或拔掉 USB，可以重新启动补录窗口续录，或从仓库根目录执行 `python stm32/lcd/load_slot.py --sram-only` 单独恢复助手。

## 补充对照录音

第一批完成后可以双击 **补录并训练.cmd**。它跳过已录好的条目，依次提示普通话、环境声及另录的验证和测试样本。每条按回车开始。中途退出后重新双击即可续录。全部完成后窗口会调用同一 Python 环境训练，并显示误唤醒和漏唤醒数。

已有完整一轮录音时，双击 **定向补录并复测.cmd** 可追加 16 条，用于区分“你好小智”和“你好小张”等相近说法。按窗口逐句录，回放确认后才保存。工具为本轮单独计数，支持中断续录。完成后会重训卷积模型，并用训练录音建立个人声学模板，在验证集选阈值，用测试录音检查漏检及误触发。模板评估还会把同一段录音的开始时间错开 0 到 70 毫秒，检验持续监听时的稳定性；报告中的 8 个位置来自同一条录音。新增的 4 条测试录音也会单独报告。结果在 `stm32/build/wake-models/mandarin-template-evaluation.json`，均为电脑上的离线结果。

在本目录打开 PowerShell。这三个命令分别采集目标词、其他说话声和日常背景声。正例可用几种自然语速。其他说话声里加入“你好”“小智”“你好小李”等容易混淆的例子。

```powershell
.\录制你好小智.cmd --split train --label nihao_xiaozhi --count 10
.\录制你好小智.cmd --split train --label other --count 10
.\录制你好小智.cmd --split train --label noise --count 5
```

另找两个时间段，把上面命令里的 `train` 分别换成 `valid` 和 `test`，各自录三类。验证集用于选择模型和触发阈值，测试集用于统计误唤醒和漏唤醒。想让不同的人都能用，可以用 `--speaker speaker02` 标记另一位说话人，并留一位单独测试。以上数量适合先走通流程，录音太少时，几条测试的结果会有很大波动。

## 训练与导出

在本目录运行以下命令。训练使用 PyTorch，实板录音使用 pyOCD 和 pyelftools。

```powershell
python -X utf8 train.py
```

要扩大现有训练集，可运行 `python -X utf8 train.py --augment`。程序为每条训练录音生成 24 个变体。对人声，它调整语速和音高、响度、开口时间，混入本板训练集的环境声，部分样本叠加轻微回声。每条完整唤醒词还会生成 4 条只保留部分发音的负样本。增强 WAV 和来源清单在 `stm32/build/wake-augmented/`，增强版卷积模型及单独的验证、测试报告在 `stm32/build/wake-models/nihao_xiaozhi-augmented/`。验证和测试继续用各自原始录音。定向补录入口会自动使用这个训练选项。

模型用约两秒的声音计算 99 帧 MFCC，经一维卷积和四段时序池化判断整句话。结果保存在 `stm32/build/wake-models/nihao_xiaozhi/`。`metrics.json` 记录独立录音里漏掉多少次目标词（`misses`）以及误触发多少次（`false_accepts`）。这个统计按两秒录音计数，连续待机的每小时误唤醒次数需要另测。

`nihao_xiaozhi.h` 包含卷积模型的权重、阈值和 C 推理函数，`candidate_templates.h` 包含从个人训练录音提取的模板。中文固件每 20 ms 从麦克风提取一帧 10 维 MFCC，保留最近 99 帧，每 80 ms 计算一次模型和模板的结果。两者在相邻时间窗内持续满足条件，才发出 `WAKE_TALK`。正常语速、相近短句以及对话结束后的再次唤醒，都可以用串口日志区分。

## 在 F413 上回放录音

以下命令在本目录运行。前两步用训练集建立声音模板，并重放验证和测试集，检查卷积模型和模板同时确认时是否触发。每条录音还会错开 0 到 70 毫秒开始。最后两步编译 C 程序并用 ST-LINK 临时加载到 SRAM。程序把原始 PCM 发给开发板，MFCC 提取和两次识别均由 F413 执行。该测试不采集现场声音，结束后重新加载进入测试前的标准助手。

```powershell
$modelDir = '..\..\build\wake-models\nihao_xiaozhi-supp1'
python -X utf8 train.py --augment --out $modelDir
python -X utf8 check_candidate.py --model $modelDir
python -X utf8 run_candidate_replay.py --model $modelDir
python -X utf8 run_candidate_replay.py --model $modelDir --run
```

模型目录中的 `candidate-check.json` 保存电脑判定，`board-replay.json` 保存每次板端判定及对应的录音文件和时间偏移。实板会回放每条录音，并对电脑端判定随偏移变化的录音复测全部八个偏移。
