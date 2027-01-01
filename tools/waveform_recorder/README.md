# 单发弹丸波形录制上位机（J-Link + GUI + 共享目录归档）

伴随固件 `0.6.0-waveform-recording` 的共享工具目录。设计与验收要求见
[Docs/Waveform_Recording_Plan.md](../../Docs/Waveform_Recording_Plan.md)。本工具只做：

**开始会话 → 固件预热并等待 RMS 触发 → 收满窗口并冻结 RAM → J-Link 读取校验 → 自动保存 NPZ/JSON → 人工填弹速与有效性 → 保存标注 → 自动等待下一发。**

录制流程的工具权限：**只 attach**；不复位、不 halt、不改发射、不发模拟触发、不写任意寄存器。另提供一个**可选的显式固件烧录**功能（见下文“可选固件烧录”），仅在空闲/未连接且无挂起窗口时、经文件选择与二次确认后才停止/复位目标并擦写应用区；不自动烧录，不影响默认录制流程权限。
`measurement_ready` 仍为 0，不发布弹丸事件或 PA8/PA9 脉冲，也不占用 CAN 传波形。

## 目录与部署

```text
tools/waveform_recorder/
  launch.cmd                    共享目录双击启动（pushd/popd 支持 UNC/空格/中文路径）
  recorder_gui.py               入口（--B 运行，临时目录重定向到 runtime/<computer>/tmp）
  recorder/                     协议/布局校验/J-Link 后端/存档/会话引擎/GUI
  firmware/<build-id>/recorder_layout.json   与固件配套的布局清单（由构建工具生成）
  config/<computer-name>/settings.json       每台调试电脑独立设置（DLL 路径、探针、速率、参数）
  captures/<YYYYMMDD>/<session-uuid>/        session.json + <capture-stem>.npz/.json/.csv
  logs/<computer-name>/<session-uuid>.jsonl  会话与 attempt 日志
  runtime/<computer-name>/                   锁/临时文件；runtime/session.lock 为共享单会话锁
  tests/                        离屏单元测试（假 J-Link 后端 + 故障注入）
  requirements-tested.txt       已验证版本（不自动安装、不自动升级）
```

- 根目录由入口脚本绝对 `__file__` 父目录推导，不依赖当前目录；所有应用管理的文件都在共享根目录，
  不回退到本机 Documents/AppData/TEMP。
- `launch.cmd` 优先使用共享设置 `config\<computer>\settings.json` 的 `python_path`（或环境变量
  `RECORDER_PYTHON`），未指定则用 `py -3`；要求 64 位 Python 3.10+ 与已安装的
  PySide6 / pyqtgraph / NumPy / pylink-square。缺失时给出明确启动错误，不自动安装。
- 启动前把 `JLink_x64.dll` 完整路径、探针序列号（可刷新枚举）、SWD 速率（1000/2000/4000 kHz）
  与布局清单填入设置并保存；`firmware/` 下只有一份 `recorder_layout.json` 时自动发现。
- 单会话锁：`runtime/session.lock` 含电脑名/PID/随机会话 ID。发现已有锁会拒绝启动并提示；
  **不会自动删除或抢占**他人锁；确认无其它会话后可在提示框选择“重命名旧锁并重试”（保留旧锁内容）。

### 布局清单生成（开发电脑）

```sh
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/<version>/.build
py -3 tools/recorder_layout.py release/<version>/.build/Shoot_Detect_CMZY26.elf \
      --out tools/waveform_recorder/firmware/<build-id>/recorder_layout.json
```

清单包含固件版本/构建标识/ELF SHA256、`s_recorder` 与录制环地址、字段偏移/宽度/读写权限、
请求 CRC 区间、枚举、SRAM1 预留与新增 SRAM1 预算（≤14,000 字节）。连接前先验证清单：
字段越界/重叠、结构或环不在 SRAM1、请求 CRC 区间不一致、采样率/参数不符等任一失败即**禁止任何
RAM 写入**。连接身份核对只检查 magic/ABI/结构尺寸/环容量与地址/固件版本字符串（确认是录制固件），**不校验 `firmware_build` 构建日期/时间**（`__DATE__/__TIME__` 每次重编译都会变化）；同一版本字符串重编译只要 RAM 地址与结构未变即可继续使用原清单。若结构或 RAM 地址改变（或固件版本变化），仍必须用配套 ELF 重新生成清单，不沿用旧地址。

## 逐发操作

1. 双击 `launch.cmd`；确认共享根目录可写（窗口底部显示保存根目录）。连接探针并等待身份验证通过
   （连接时只读取身份并逐项匹配）。启动/连接时自动执行恢复扫描，历史待标注/孤立/损坏/临时文件
   列在“共享目录恢复扫描”中；**不自动开始射击会话**。
2. 选择后窗（5…60 ms 整数）与 RMS 参数（默认 15 ms / dc_shift 12 / 16 点 / 最小 16 码 / 4.0× / 确认 2 点）。
   这些只影响下一次 ARM；等待或录制中修改不会改变当前发。点击“开始会话”。
   状态显示“等待单发”后操作者再发射。此按钮**只布防**，不控制发射机构。
3. 板端 RMS 连续越限确认后收满后窗并冻结；GUI 自动读取（每块 ≤512 半字）、校验物理 CRC 并保存
   NPZ 与 pending JSON，随即显示本发波形。**保存成功前不会 RELEASE，也不会自动布防下一发。**
4. 每发弹速输入框初始为空，必须人工填写：
   - `确认有效`：只接受有限正数 m/s，拒绝空、0、负数、NaN、Inf；
   - `确认无效`：可留空速度；若填写同样必须有限正数；无效数据一律保留不删除；
   - `确认…并继续`：先提交标注 JSON，成功后才 RELEASE，再以新 nonce/新序号自动 ARM 重新预热；
   - `确认…并结束`：提交标注并 RELEASE 后回到空闲，不再布防。
   备注可留空，建议说明误触发、截尾或参考测速不可信。弹速不会自动带入下一发。
5. 等待期间保留上一发波形与标注标签；状态栏明确显示正在等待的新发号，不会把新发号标到旧曲线上。
   横轴为触发相对时间，触发线固定 0；纵轴可切换 ADC 原始码或差分电压 `(code−2048)×VDDA_mV/2048`
   （VDDA 取该发冻结值）。绘图仅视觉连线，文件不插值/不平滑/不降采样。

### 取消、停止与中止

- **取消等待**：仅 WARMUP/ARMED 可用；发送 CANCEL(scope=0) 后由固件进入 ABORTED，GUI 记录
  attempt 日志并自动 RELEASE 回空闲；**不停止 ADC、不改发射**。
- **停止会话**：等待中 → 取消等待；已触发 POST/FINALIZING → 当前一发收完并保存，不再布防；
  待标注/读取/保存中 → 当前发完成标注与释放后结束；不会隐式停止 ADC 或关光。
  若点击时板端已进入 POST，固件对 scope=0 返回 BUSY，GUI 自动改为“当前一发完成后停止”。
- **中止当前录制…**（需确认）：发送 CANCEL(scope=1)，允许丢弃尚未完成/已触发未冻结的窗口并记录
  attempt 日志；FINALIZING/READY 返回冲突，不删除已经 READY 的原始波形。发现 ABORTED 时先写日志
  并显示原因，人工点击“确认中止并释放”后才 RELEASE。
- 发生硬件资格丢失、采样段变化、丢样计数增加、序号缺口/重复等，固件会中止尚未完成的窗口并保留
  原因；READY 的冻结数据不会被后续故障改写。

## 可选固件烧录（HEX/BIN/ELF）

- 仅当状态为“未连接”或“空闲（可开始会话）”，且没有待标注录制、未在等待/录制/释放、没有待确认的
  中止录制时，左侧“固件烧录（可选）”的 **烧录固件…** 按钮可用；会话进行中禁用。
- **合法固件来源**：仓库根 `release/<版本>/Shoot_Detect_CMZY26.hex`（或同名 `artifacts/Shoot_Detect_CMZY26.bin` /
  `artifacts/Shoot_Detect_CMZY26.elf`）；本版为 `release/waveform-recording-v0.6.0/Shoot_Detect_CMZY26.hex`。
  注意 `tools/waveform_recorder/firmware/<build-id>/` 里只有布局清单 `recorder_layout.json`，不是烧录镜像。
  文件选择对话框默认打开最近修改的 `release/<版本>/` 目录，并接受 `.hex`、`.bin`、`.elf`。
- 格式解析：
  - HEX 解析校验和/记录类型/扩展线性地址；BIN 固定基址 `0x08000000`；ELF 按小端 ELF32 ARM 的
    PT_LOAD 段解析（发布 `artifacts/*.elf` 与 BIN 生成相同的应用区镜像；链接对齐空隙在 HEX 中缺失字节
    按未编程 `0xFF` 处理）。
  - 必须覆盖应用起始地址 `0x08000000`（向量表）；任何数据落在应用区
    `[0x08000000, 0x0801C000)` 之外（包括设置区 `0x0801C000` 与校准 A/B 区
    `0x0801D000..0x08020000`）即拒绝。
  - 烧录镜像补齐为整个 112 KiB 应用区（未用字节 `0xFF`），确保旧应用残留被擦除；**不调用芯片整体
    擦除**，设置/校准页永不触及。
- 确认对话框显示文件名/格式/字节数/地址范围/SHA256 与警告；默认按钮为“否”。
- 烧录通过 `pylink` 的 flash loader 执行（内部 halt + 按地址擦除/编程），随后由本工具回读整个
  112 KiB 逐字节校验，再复位运行新固件；失败时关闭链路并回到“未连接”，错误写入窗口日志/共享
  `logs/startup_errors.log`，可重试或重新连接。
- 烧录完成后不会自动连接：需重新点击“连接”做身份核对，并确认当前布局清单与新固件来自同一 ELF
  构建（不匹配会拒绝任何 RAM 写入；重构建后用 `tools/recorder_layout.py` 重新生成清单）。
- 真实探针上的烧录/校验/复位行为需在台架上验证（本机离线测试仅覆盖 HEX/BIN 解析与边界、服务门控、
  假后端烧录流程与 GUI 确认/进度/失败路径）。

## 文件格式

- 文件名 stem：`<UTC YYYYMMDDTHHMMSS.mmmZ>_<session短ID8>_<发号6位>_<nonce短ID8>`，例如
  `20270101T123456.789Z_a12b34cd_000023_9e41b082`。不含弹速与有效性；改标注不改名、不覆盖 NPZ。
- **NPZ schema=1**：仅 `adc_raw` 一维数组，显式小端 `<u2`，时间顺序（已按 `oldest_offset` 旋转），
  长度 N、元素 0…4095；`allow_pickle=False`，无压缩、无时间列、未去直流。
- **JSON schema=1**：分组 `identity / time / waveform / source / adc_power / trigger / integrity /
  annotation / software / storage`。64 位量（nonce、窗口/触发 64 位索引、tick）以十进制字符串保存；
  `null` 表示未知，不伪造 0。`time` 里的 PC 时间不是硬件发射时间；恢复的未知布防时间保存为
  `null` 并注明 recovered。`integrity` 区分 MCU 物理顺序 CRC（`mcu_crc32`）与磁盘 NPZ 文件 SHA256，
  并记录冻结时错误计数、极值、削顶/近轨告警、READY 时缺失资格提示。
- **CSV**（仅显式“导出 CSV…”生成）：列固定为 `sample_index,time_us,adc_code,differential_mv`，
  `time_us=(i−trigger_index)×10`，`differential_mv=(adc_code−zero_code)×vdda_mv/zero_code`；导出失败
  不撤销已成功的 NPZ/JSON。
- 提交顺序：临时 NPZ（UUID 名）→ flush/fsync/关闭 → 重读核对类型/长度/逐点 → SHA256 → 同目录不覆盖
  重命名 → 临时 pending JSON（`waveform_committed=true, annotation_committed=false`）→ flush/fsync/
  重读 → 不覆盖重命名（**最终 JSON 是成对文件的完整提交标记**）→ 重开最终文件核对。目标存在且内容
  不同则冲突停止，绝不覆盖。标注更新只替换 JSON：先核对 `annotation_revision` 未被外部更改，写临时
  文件校验后同目录替换并重读确认；NPZ 字节保持不变。

## 共享目录故障与恢复

| 情况 | 处理 |
|---|---|
| NPZ+JSON 均合格、pending | 列为待标注，不自动 ARM；可载入后更新标注 |
| 均合格、已标注，MCU 仍 READY | 重连/重查后按录制键匹配并释放（GUI 需人工确认标注/结束时才会发 RELEASE） |
| 只有最终 NPZ | 视为孤立波形；不伪造参数，需人工处理 |
| JSON 引用的 NPZ 缺失或 SHA 不符 | 标为损坏记录；禁止作为已保存结果释放 MCU，保留现有文件 |
| 仅临时文件 | 列为未完成提交，不自动删除、不当作正式数据 |
| 新 GUI 发现 MCU 有未归档 READY | 优先读取恢复这一发（未知原布防时间留 null + recovered）；若共享目录已有相同录制键记录则复用而不重复写文件 |
| 网络不可达/只读/写满 | 停止推进并保留 MCU READY 与 PC 内存副本；恢复后点“重试”，禁止回退本地存储 |
| 重命名已成功但响应丢失 | 重试时发现目标已存在并核对 SHA/内容：一致则复用，不一致则报冲突，不覆盖 |
| USB 拔出/探针被占用 | 状态进入可恢复错误；点“重新连接”重读身份/状态后恢复；不盲目重发 ARM/RELEASE |
| 目标复位/掉电 | heartbeat 回退、nonce/ack/编号清零可检测；旧任务记入日志视为丢失，不把新窗口拼到旧文件 |

不宣称跨两个文件的原子事务，也不宣称能抵御 SMB 文件服务器突然掉电或目标与共享目录同时不可用。
SMB 实际故障、真实探针负载与弹丸触发性能必须另列台架证据。

## 离屏测试（不需要探针/硬件）

```sh
QT_QPA_PLATFORM=offscreen py -3 -m unittest discover -s tools/waveform_recorder/tests -p "test_*.py" -v
```

覆盖：布局清单校验与拒绝、请求 CRC 编码与身份门控（不一致时零写入）、假 J-Link 后端的
ARM/CANCEL/RELEASE/重复/冲突语义、READY 稳定读取（旋转/CRC/撕裂发布序号/短读/CRC 错 3 次重读）、
保存/标注/释放闭环与速度校验、停止/取消/中止范围、复位与重连恢复、断网/只读/磁盘满/重命名响应丢失
的确定性故障注入、启动扫描分类、单会话锁不抢占、中文/空格路径与不依赖 CWD、以及 Qt offscreen
主窗口冒烟。**真实探针访问、真实 SMB 故障与真实弹丸波形未在本机验证**（台架阶段 6 待做）。

## 重要边界

- 只有板端短窗 RMS 触发，触发零点包含去直流、RMS 窗与门限延迟，不等于弹丸真实入射时刻；前窗
  500 点（5 ms）用于覆盖这段不确定性。
- 首版一个检测面/单通道；参考弹速来自人工填写的外部测量，不由本波形反推。
- RMS 误触发正常保存并人工标 invalid；报“发射但未触发”时没有硬件时标，无法事后伪造波形，只能记
  人工报告日志、取消后调参数重试。
- 待标注时再打一发不保证录到（单槽此时冻结），只能记入备注。
- 固件升级后若旧 `firmware/<build-id>/` 清单已被移除，而本机设置里仍保存着旧路径，工具会自动回退到
  `firmware/` 下唯一的 `recorder_layout.json`，清除失效设置并在日志区提示；`firmware/` 下同时存在
  多份清单时不会猜测，需在“布局清单”栏用“浏览…”显式选择与已烧写 HEX 配套的那份（或删除多余旧清单）。
  顶部信息条显示当前清单的 `build-id`，连接前可与烧写镜像核对。布局清单失败时不会创建 J-Link 后端，
  “连接”按钮仍可点击以在修复清单后重新加载。
