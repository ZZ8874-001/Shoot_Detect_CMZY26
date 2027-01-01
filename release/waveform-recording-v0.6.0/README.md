# 0.6.0-waveform-recording

按[Docs/Waveform_Recording_Plan.md](../../Docs/Waveform_Recording_Plan.md)实现临时单发弹丸波形录制：
固件增加原始切片观察者、无HAL录制核心与共享RAM协议；共享工具目录增加J-Link读取（pylink-square真实后端）、
GUI逐发标注、共享目录归档及显式可选固件烧录（HEX/BIN/ELF）。**本机未接板卡或共享服务器，未烧写；
离线测试/构建通过，台架阶段6尚未验证。**

> 本构建为同版本名的修正镜像（构建标识 `Jan  2 2027 00:46:02`）：在上一稿把共模门限放到60 mV后，
> 实板暗场已通过，但100%有光时TIA输出偏中轨约45 mV且带约100码峰峰尖峰，仍卡在LIGHT_ANALOG共模包络，
> 故把共模门限进一步放宽到150 mV并保留其余放宽的噪声/稳定性门限。必须烧写本目录 HEX 并使用配套布局清单
> `tools/waveform_recorder/firmware/0.6.0-waveform-recording-d3a44bef6f25/recorder_layout.json`。

## 发布文件与操作

| 文件 | 用途 |
|---|---|
| [Shoot_Detect_CMZY26.hex](Shoot_Detect_CMZY26.hex) | 应用区烧录镜像，起始0x08000000 |
| [artifacts/Shoot_Detect_CMZY26.elf](artifacts/Shoot_Detect_CMZY26.elf) | 本版Ozone符号（含`s_recorder`/`g_waveform_ring`/`g_recorder_layout`） |
| [artifacts/Shoot_Detect_CMZY26.bin](artifacts/Shoot_Detect_CMZY26.bin) | 二进制镜像，基址0x08000000 |
| [SHA256SUMS](SHA256SUMS) | 发布文件SHA256 |
| [SOURCE_SHA256SUMS](SOURCE_SHA256SUMS) | 源码、配置、测试、工具与文档快照（路径相对仓库根） |

烧写后确认`g_firmware_version="0.6.0-waveform-recording"`并加载本版ELF。构建中间文件只在Git忽略的
`.build/`，旧版本镜像未改动。上位机工具在`tools/waveform_recorder/`（共享部署时整体复制该目录，
按[README](../../tools/waveform_recorder/README.md)操作）；与镜像配套的布局清单为
`tools/waveform_recorder/firmware/0.6.0-waveform-recording-d3a44bef6f25/recorder_layout.json`
（由`tools/recorder_layout.py`从本发布ELF生成，ELF SHA256 `d3a44bef6f25…`）。
**必须烧写与本版 ELF/清单配套的 HEX**；若重新本地构建或烧写了其它镜像，需用该 ELF 重新生成
`recorder_layout.json` 放入 `firmware/<build-id>/` 并在 GUI 设置中选择；身份校验只核对录制固件版本/协议/RAM结构地址，**不校验构建日期**（`firmware_build` 仅展示），版本/结构不符会拒绝任何写入。

## 本版门限放宽（实板启动诊断）

1) 首轮实板 CSV：`failure_stage=6 APP_START_ANALOG`，`analog_check_faults=24`（COMMON_MODE+连带
REFERENCE_UNSTABLE），`s_cal` 未开始（`job_id=0/accepted_points=0/windows=0`），30 s 任务超时被写成
`status=4 FAILED / reason=6 TIMEOUT`。暗场 CH5≈2040/CH6≈2044（均值偏中轨约4.5 mV），但诊断极值包络被
约100码峰峰尖峰撑开，25 mV 门限余量不足。
2) 放到60 mV后第二轮实板 CSV：**暗场标定已通过**（`dark_cal_done=1`、`job_id=1`、`windows=10`、
`accepted_points=100039`、`resets=0`、`rms_q8=3379`），转为卡在有光模拟检查：
`failure_stage=16 APP_START_LIGHT_ANALOG`、`failure_phase=1`、`diag_ch5=2041`、`diag_ch6=1943`
（100%有光时TIA输出偏中轨约45 mV）、`common_mode_mv=1608`、`analog_check_faults=24`，60 mV 下均值
余量只剩约37码仍被尖峰包络突破，再次30 s超时。
3) 本版把共模门限再放宽到150 mV：按VDDA≈3306 mV，允许的CH5+CH6极值和约3724..4466，覆盖有光均值
3984及约±100+码的尖峰包络，同时仍拒绝严重共模异常（如单端码和5048的light_common测试仍失败）。

放宽内容（仅默认门限；采样、标定算法、CRC/Flash/录制协议未改）：

| 常量/默认值 | 原值 | 现放宽为 |
|---|---:|---:|
| `App/board.h` `BOARD_ADC_COMMON_MODE_MV` | 25 mV | **150 mV**（先60，暗场通过后有光仍超限） |
| `s_startup_config.reference_span_mv` | 5 mV | **15 mV** |
| `s_startup_config.mean_floor_codes` | 4 码 | **8 码** |
| `s_startup_config.noise_floor_q8` | 256（1码RMS） | **2048（8码RMS）** |
| `s_startup_config.noise_spread_percent` | 25% | **60%** |

仍保留的检查：参考均值范围 `reference_tolerance_mv=100`、CH5/CH6/差分削顶范围
`clip_low=32/clip_high=4063`、参考帧数5、连续10个1万点稳定窗口、幅度/漂移/噪声突变门限
（放宽后的默认值）、30 s 任务超时、有光静态复核等。若实板仍有异常尖峰导致不稳定，应先检查模拟前端；
本版仅按用户要求放宽门限。

## 固件改动（相对 0.5.1）

- **原始切片接口** `AdcStream_SetSamplesObserver()`：同一DMA遍历内仅在注册观察者时复制到私有64半字
  暂存，读取后仍执行原快照与`AdcStream_ValidateView()`，仅`BOARD_OK`同步交付。BUSY不发布/不推进，
  EXPIRED沿用原丢样统计；跨物理尾部仍交付连续切片。未改采样率、DMA环、ADC/OPAMP配置。
- **`App/detect/waveform_recorder.*`（无HAL）**：去直流Q16/对称舍入、预热10,000点估计噪声与门限、
  Q4残差短RMS窗（4/8/16）、首个越限样本k、连续越限确认（1…16，k仍为首个越限点）、前窗固定500点
  （5 ms）+后窗5…60 ms（N=500+post_ms×100≤6500）、独立6500半字录制环、`oldest_offset`、冻结min/max、
  分片CRC（每轮Service≤128半字）、原因码固定且保留首个。
- **`App/app/recorder_control.*`**：`s_recorder`共享结构（ABI 1，magic `0x31524357`“WCR1”，
  实际428字节≤448，`firmware_version` 28字节可容纳24字符版本+NUL，静态断言防止截断）：身份/请求邮箱/
  应答实时状态/冻结描述符（先奇后偶发布序号）。ARM/CANCEL/RELEASE语义、重复原应答、同序号异内容冲突、
  半请求/CRC不符不执行、保留字段非零INVALID、请求序号单调不复用。ARM资格（启动完成+阶段18 READY+
  有光静态有效+100%发射+供电/前端/时钟/采样粗检+ADC运行+无诊断/校准/Flash/脉冲/待发事件，CAN离线允许，
  `measurement_ready`保持0）；连续性段→丢样→代次→资格（BUSY/read-retry不计）；FINALIZING容忍后续故障；
  READY数据不被后续故障改写；`RecorderControl_IsOccupying()`非IDLE返回true。
- **维护互斥**：录制占用时调试邮箱与`App_HighpassRequest`/`App_CalibrationSave`对修改采样/光源/
  校准/Flash的请求返回BUSY；明确STOP/关光/真实硬件故障优先（先`AbortUnfinished`再执行原安全动作）。
- **`Board_McuUid()`**读取96位UID；新增源文件登记`app.mk`。
- **SRAM1预算**：环13000+切片暂存128+RMS历史64+`s_recorder`428+其它私有292=**13,912/14,000字节**；
  SRAM1预留至0x2000AEF0，余4,368字节；`g_recorder_layout`（81字段×36B+24B头）位于Flash只读区。

## 上位机工具（`tools/waveform_recorder/`）

- `launch.cmd`（`pushd/popd`、`-B`、非零退出`pause`）、`recorder_gui.py`（启动/未捕获异常写入共享
  `logs/startup_errors.log`并弹窗）、`recorder/`、`firmware/<build-id>/recorder_layout.json`、
  `README.md`、`requirements-tested.txt`、`tests/`。
- J-Link后端按pylink-square 2.0.1实际API：`Library(dllpath=..., use_tmpcpy=False)` + `JLink(lib=lib)`；
  录制流程只attach、不复位/halt/发射控制、地址白名单来自已校验清单；后端延迟到点击连接时创建，空DLL/
  探针失败在窗口日志显示不闪退；单控制器线程串行J-Link（10 Hz轮询），独立存档线程执行全部共享目录I/O。
- 逐发闭环：ARM（新随机64位nonce/新递增request_seq）→WARMUP/ARMED→READY→一致读取（稳定发布序号、
  ≤512半字分块、物理CRC、重读描述符、最多3次完整重读）→NPZ(`<u2`时间顺序)+pending JSON原子提交
  （UUID临时名+fsync+重读+不覆盖重命名）→人工弹速/有效性标注→先保存标注JSON（核对revision）再RELEASE
  →自动下一发。文件名`YYYYMMDDTHHMMSS.mmmZ_<session8>_<发号6>_<nonce8>`；JSON schema=1含
  identity/time/waveform/source/adc_power/trigger/integrity/annotation/software/storage；CSV仅显式导出。
- 失效布局清单路径自动回退到`firmware/`唯一清单并清理旧设置；清单失败不创建后端但可点击连接重试。
- **可选固件烧录**：仅未连接/空闲且无挂起窗口时；“烧录固件…”选择`.hex/.bin/.elf`（默认打开最近
  `release/<版本>/`，校验和/记录/PT_LOAD、必须覆盖0x08000000、拒绝越出应用区[0x08000000,0x0801C000)，
  默认对话框目录为最近 release），二次确认后按112 KiB应用区全擦写（空余0xFF，保留设置/校准区，不做
  全片擦除），flash loader烧写后回读整区校验并复位，状态回未连接、提示重新连接与核对布局清单。

## 本地验证

- `py -3 tools/check_adc_configuration.py`：PASS（未改`.ioc`/生成配置）。
- `py -3 tools/selftest_drivers.py`：**88条PASS**（新录制核心/协议/4个真实应用+ADC场景+全部既有回归；
  共模150 mV下 light_common/light_saturation/common_mode_low/common_mode_timeout 等负例仍按预期失败，
  漂移/噪声变化/削顶/缺口/超时负例仍触发）。
- 宿主工具离屏测试：**45个测试全部通过**（布局校验/回退、身份门控、请求协议、READY读取重试、保存/
  标注/释放闭环、停止取消中止、复位/重连、故障注入、锁/路径、GUI逐发闭环、可选烧录解析/边界/门控/GUI）。
- ARM GCC独立构建零警告；`check_driver_build.py`：image end `0x08011620`<0x0801C000，DMA
  `0x20000248+16384`，SRAM1 reserved through `0x2000AEF0`，free 4,368字节；`recorder_layout.py`：
  81字段/428B/环6500×2@`0x20006018`、新增SRAM1 13,912/14,000B全部通过。
- 未修改`.ioc`、Core生成区、标定/Flash格式、旧release或根`build/`产物；未连接/烧写硬件。

## 待台架验证

- 150 mV门限后的实板有光模拟检查/有光标定/READY、录制/J-Link期间错误计数不增长、真实单发/正负响应/
  默认与最大窗口/长期等待/误触发。
- 可选固件烧录在真实探针上的擦除/编程/回读/复位行为。
- 真实SMB/UNC、只读/磁盘满/断网/重命名响应丢失、探针占用/USB拔出/复位恢复。
