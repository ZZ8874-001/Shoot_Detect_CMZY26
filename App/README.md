# 驱动底座约定

当前版本`0.7.4-clock-origin`：在原有驱动、双阶段静态标定、双向τ维护与双份Flash基础上，接入单光门1–40 m/s流式DSP检测流水（`GateDetector`→`GateApp`/`s_gate`/`s_gatecal`）。READY后自动进入SHADOW（完整检测、计数与RAM记录，不产生正式GPIO/CAN事件）；ACTIVE需显式命令17/CAN 0x34切换且要求预热/历史合格。内置参数包为研究分支冻结暂定包（provisional，speed_authorized=0），正式测速资格仍未授予；新独立数据验收、真板动态共模和台架验收尚未完成。

旧版静态说明见[启动时序](../Docs/Startup_Sequence_Audit.md)及[联调说明](../Docs/Driver_Bringup.md)。暗场与有光结果分开保存；有光稳定性不合格不能进入最终READY，超时关闭发射并提供必要RAW排查。首个台架命名工程配置（`BOARD_ENG_PROFILE_GATE_SHADOW`）把共模门限设为150 mV、参考跨度15 mV、均值底限8码、噪声底限2048 Q8、噪声变化60%，属工程配置而非模拟规格。

当前新增：开机只做静态标定并阶跃100%发射；τ改为显式任务，沿用当前连续ADC。显式SAVE维护可停流并双份固化，结束后完整重检。详见[双向标定](../Docs/Highpass_Calibration.md)。模型失败不伪造参数；电气故障仍安全退出。

接口对齐调查：[TIM1临时80 MHz时间标定](../Docs/TIM1_80MHz_Time_Calibration_Investigation.md)，说明规范停流、EVENT/ACK四时刻、恢复新段及正常采样时基锚定。当前仅有调查文档，PA8/PA9双输出、固件命令及`.ioc`未按该建议变更。计划[D0/D1/D2通信与时钟同步对齐](../Docs/Shot_Timing_Detector_Plan.md)已按[对齐状态与协议](../Docs/Shot_Timing_Alignment_Status.md)实现；D3/D4改线、停流和高速窗仍未实施。

## 分层与构建

| 路径 | 职责／命名前缀 |
|---|---|
| `board.h`、`bsp/board.c` | 外设句柄的手写 `extern` 唯一入口、板级常量、配置检查；`Board_` |
| `bsp/adc_stream.*` | ADC内核/连续采样分离、历史窗口、有效摘要和32点诊断；`AdcStream_` |
| `bsp/board_boot.*`、`bsp/power_monitor.*` | 早期GPIO/复位/MX证据、最低电源门与实测资格；`Board_`、`PowerMonitor_` |
| `detect/startup_cal.*`、`startup_config.*` | 纯整数暗场/有光静态标定及参数默认值/校验；`StartupCal_`、`StartupConfig_` |
| `detect/highpass_cal.*` | 无HAL的双向指数恢复估计及Q31极点系数；`HpCal_`；仅系数拟合使用float |
| `bsp/cal_store.*`、`bsp/cal_flash.*` | 无HAL双槽事务、受限Flash/ECC后端；`CalStore_` / `CalFlash_` |
| `detect/calibration_record.*` | 固定旧光学校准记录ABI、语义和采样/供电条件匹配；`CalRecord_` |
| `detect/gate_profile.*`、`detect/gate_package.*` | 256 B GateProfile固定ABI/CRC/范围校验与960 B schema3负载；`GateProfile_`、`GatePackage_` |
| `detect/gate_profile_store.*`、`detect/gate_profile_default.c` | 运行参数/暂存区与原子应用、内置冻结暂定参数包；`GateProfileStore_`、`s_gate_staging` |
| `detect/gate_detector.*`、`detect/gate_event_policy.h` | 无HAL流式FIR5/双窗差/守护配对/分阶段精算/质量分类/速度候选；事件序号与正式帧资格纯策略；`GateDetector_`、`GateEventPolicy_` |
| `app/gate_app.*` | 检测模式、历史适配、事件序号/缺口、GPIO配对预约与速度帧发布、观测结构；`GateApp_` |
| `app/gate_marker.*` | D2正常时基按需标记：0x40…0x45能力/准备/布防/多帧读数/取消/绑定、单在途组与条件失效；`GateMarker_`、`s_marker` |
| `comm/cal_control.*` | 校准/检测CAN编解码/去重/有界应答（0x30…0x36及0x40…0x45）；应用注入dispatch，comm不反向include app |
| `bsp/sample_clock.*` | TIM1/TIM15 级联及一致快照、段基数B与代次；`SampleClock_` |
| `bsp/pulse_out.*` | 共用 TIM1 的独立双路脉冲；全局tick到段内16位比较值换算；`PulseOut_` |
| `bsp/analog_out.*`、`bsp/emitter_pwm.*`、`bsp/board_led.*` | 门限、比较器、发射 PWM 和板灯 |
| `bsp/driver_logic.*` | 不依赖 HAL 的游标、窗口、脉冲队列（全局tick+代次）及整数运算；`DriverLogic_` |
| `comm/can_raw.*` | 标准数据帧的有界收发队列及维护TX中止；`CanRaw_` |
| `app/main_app.*` | 启动、调度、状态和调试邮箱；`App_` |

依赖方向：`app → comm/detect/bsp`；`comm/bsp → HAL`；`detect`只使用无HAL依赖的摘要类型及参数，不依赖CAN。include guard 使用 `APP_<文件名大写>_H`；类型以 `_t` 结尾；私有状态 `static`，观测量归入唯一命名的模块结构。注释说明决策原因。

新增源文件必须在根目录 `app.mk` 显式登记，文件名全局唯一。CubeMX 重生成后检查 Makefile 的 `-include app.mk` 位于 C_INCLUDES 之后、CFLAGS/OBJECTS 之前；检查 `main.c` USER CODE 中的 `App_Init()`、`App_Loop()` 和 TIM7 节拍入口。

## 外设与回调归属

| 资源／回调 | 唯一所有者 | 规则 |
|---|---|---|
| ADC1、DMA2_CH3 Request 0 | `adc_stream` | CH5 差分单 rank、4x 右移 2、100 k 输出/s、循环 DMA，16 KiB SRAM1 |
| `HAL_ADC_ConvHalfCpltCallback`、`HAL_ADC_ConvCpltCallback` | `adc_stream` | 仅累计边界通知，不等待此通知才消费 |
| `HAL_ADC_ErrorCallback` | `adc_stream` | 只置错误标记，主循环结束采样段 |
| TIM2 | `sample_clock` | 20 MHz ETR /2、ARR=99，TRGO=Update，PB3 100 kHz |
| TIM1、TIM15 | `sample_clock` 管计数；`pulse_out` 仅管 TIM1 比较通道 | TIM1 溢出经 TRGO 推动 TIM15；无溢出中断 |
| TIM1_CH1／DMA1_CH2 Request 7 | `pulse_out` | PA8、X1.3、原理图 CNT_INT_2、离开 |
| TIM1_CH2／DMA1_CH3 Request 7 | `pulse_out` | PA9、X1.4、原理图 CNT_INT_1、中心 |
| `HAL_TIM_OC_DelayElapsedCallback`、TIM1 两路 DMA 私有回调 | `pulse_out` | 边沿由硬件生成；DMA TC 只表示下降比较值已写入 |
| DAC1_CH1、COMP2 | `analog_out` | DAC 常开、无 DMA，比较器默认关闭 |
| TIM16_CH1 | `emitter_pwm` | 无 DMA；运行中 UDIS 保护 ARR/CCR 成组写入，自然周期边界生效 |
| CAN1 RX0/SCE 回调 | `can_raw` | ISR 最多搬 3 帧；发送和超时处理在主循环 |
| `NMI_Handler`的USER CODE | `Core/Src/stm32l4xx_it.c`转发`CalFlash_HandleNmi` | 仅匹配受保护校准区读地址的Flash ECC可返回；其它NMI安全输出低并停机，不在ISR写Flash |
| `HAL_TIM_PeriodElapsedCallback` | `Core/Src/main.c` | TIM7 保持 HAL_IncTick，再转给应用节拍标记 |

生成区保留的 DAC DMA2_CH4 和 TIM16 DMA1_CH6 句柄本版不启动，不构成运行时 DMA 负载；TIM6_DAC IRQ 在运行时关闭。无需为保持 DAC 开启而启动 DMA。

同一驱动模块只导出一个命名观测结构：`s_adc`、`s_pulse`、`s_can`、`s_analog`、`s_emitter`、`s_app`、`s_board`、`s_power`、`s_clock`、`s_cal`、`s_hpcal`、`s_store`、`s_control`；检测新增`s_gate`（模式/预热/计数/最近事件/输出与速度计数）、`s_gatecal`（参数来源/ID/宽度域/CRС/持久化）及`gate_event_history[16]`、`s_gate_staging`（≤1024 B暂存）；D2标记新增`s_marker`（状态/任务/标记号/来源段/代次/资格/最近目标与结局/计数）。Ozone表达式采用结构成员形式，例如 `s_adc.read_dropped`、`s_gate.confirmed_count`、`s_gatecal.profile_id`、`s_can.rx_frames`，不再为同一模块增加逐项裸全局。所有文件级私有可变状态也归入模块命名的私有结构。ADC DMA缓冲仍单独放置在16 KiB的NOLOAD区，避免改变采样环布局。当前开发镜像版本为`0.7.3-gate-shadow`。

## 数据与时间接口

`AdcStream_GetSnapshot()` 的 `written` 为该采样段已经提交的样本数；位置使用半开区间 `[first, first+count)`，0 号槽的首组结果丢弃。每次启动／恢复都增加 `segment`，不同段的样本序号不能直接相减。

窗口步骤：取得快照 → `AdcStream_GetView()` → 读取最多64点 → 再取得快照 → `AdcStream_ValidateView()` → 仅`BOARD_OK`时提交结果。视图最多两段`const volatile uint16_t *`，不复制整窗；保护裕量32点，地址不能长期保存。获取与完成校验均重新读取硬件游标；`BOARD_BUSY`只表示计数快照竞争，必须保留消费游标并由下一主循环重试。`BOARD_EXPIRED`表示覆盖/覆盖裕量不足，才可计数并跳过该切片。原`AdcStream_ViewStillValid()`保留为兼容查询，但false包含忙，不能用它决定丢样。

`s_adc.snapshot_busy`记录快照竞争次数，`s_adc.read_retries`记录消费重试次数；它们允许正常增长。`s_adc.read_overwritten`记录因覆盖或保护裕量不足丢弃的点数，`s_adc.read_dropped`为消费丢弃总点数。`s_adc.dma_written`和`s_adc.consumer_pos`为本段低32位生产/消费位置，`s_adc.backlog_max`为消费积压峰值。不要把重试计数解释成DMA丢样。`0.1.1`修复及`0.1.2`结构整理证据见[ADC drop调查](../Docs/ADC_Drop_Investigation_20261228.md)。

`SampleClock_Capture()` 读取低位—高位—低位，若低位变化或位于 0/65535，返回忙。`SampleClock_CaptureSnapshot()`同时返回全局累计`ticks`、本段硬件清零时原子保存的基数`base`、每次`Prepare`递增的代次`generation`及段内16位`local=(ticks-base) mod 65536`；跨段累计时间保留。硬件 32 位每约 11.93 小时回绕；主循环按模差扩展 64 位，必须在一圈内持续读取。测量时间单位 10 µs；`view.trigger_tick` 是该窗口首个样本所属触发时刻，尚未加过采样组有效采样点偏移、模拟群延迟或物理标定。时间在采样或采样前时钟探测期间推进，维护停钟期间不推进，跨段不可声称连续测量；有效样本映射仍使用各段 run_start_ticks。

`PulseOut_Schedule()`/`SchedulePair()` 只接受当前时间未来 3–5000 tick 内的全局绝对目标并记入当前采样时钟代次；每路总在途深度 8，脉宽固定 5 tick，脉冲之间至少留 3 tick 装载裕量。队列、CAN输出目标和超期判断保留全局tick；布防时先校验目标代次和全局提前量，再统一把上升CCR、DMA下降比较值及ISR延迟检查换算为段内16位`(target-base) mod 65536`，装载后按硬件CNT再次核对剩余裕量。跨代次的排队/已布防脉冲计入`stale`并丢弃，不写入新段CCR。`s_pulse`新增`arm_failed`、`arm_late`、`dma_errors`、`stale`；`completed`只表示两次比较完成并确认下降DMA装载，不等于对端捕获。`PulseOut_SchedulePair(exit,center,&mask)`在单一临界区先以队列副本核验两路再分别提交，成功位掩码bit0=离开、bit1=中心；一路失败不清除另一路或其它的已预约脉冲，过期不补发。所有驱动只能从主循环调用，名称含 `OnCompare` 及 HAL 回调的入口除外。

`CanRaw_Send()` 只入队；`CanRaw_Service()` 每圈最多提交一帧；`CanRaw_Receive()` 每次取一帧。发送支持标准 ID 0–0x7FF、DLC 0–8；RX/TX 各 16 槽，满则拒绝或丢弃并计数。`CanRaw_MaintenanceAbort()`清空软件TX队列并请求中止全部在途硬件邮箱，`CanRaw_Service()`确认后`CanRaw_TxIdle()`才为真。FIFO0精确接收标准数据帧`0x520`，应用先交`CalControl_OnCan()`处理v2操作码0x30…0x36及0x40…0x45与0x521回复（0x34设模式、0x35建立epoch、0x36查询字段、0x40…0x45 D2标记，0x36/0x40/0x43查询不进入状态修改去重缓存），其余交`ShotReport_OnCan()`处理原0x20空闲两线探测，不自动回显。旧0x20探测非当前epoch时只能经注入的`ShotReport_SetEpochRequester`（main_app路由至`GateApp_SetEpoch`，要求检测OFF）建立会话，不得在comm层直接换代。`shot_report`在ACTIVE已确认epoch下发布五帧v2时间戳（0x523…0x527），并在该事件五帧排空之后、下一事件头之前发送新增速度帧0x528（DLC8大端：seq u16、epoch u32、speed mm/s u16；0xFFFF无效，1000…40000有效）；速度帧缺失不影响时间戳记录。单事件总截止100 ms覆盖TX忙、五帧编码/发送、排空与速度帧等待各分支。`ShotReport_AbortPending()`在离开检测/维护/故障时清待发并退休epoch（保留退休环拒绝复用）。GPIO两路相对各自估计值延迟30 ms（3000 tick，ceil到整数tick）分别事务式预约，过期不补发；ACTIVE要求`s_gate.epoch==s_shot_report.epoch!=0`，头帧epoch与两者不一致时拒绝发布。

`CanRaw_Init()`返回`BOARD_OK`仅表示异步启动请求已受理；在`CanRaw_IsReady()`之前收发返回未就绪。Service以寄存器确认总线同步，不调用带10 ms忙等的HAL_CAN_Start；超过1秒置启动故障，仍继续观察迟到就绪，恢复后清当前bit17而保留历史。CAN允许离线，不参与本地ADC初始化/校准/采样/暗场标定门；CAN故障另报communication_faults，不触发本地致命灯态。HAL监听态只在INAK/SLAK均清零后提交；回调仍归`can_raw`。启动阶段状态/原因写`s_can.startup_*`、`failure_stage/failure_error`；原`s_can.errors/last_error`只累计运行时IRQ错误，不能排除初始化失败。

## 启动与恢复依赖

不再使用2 s统一空等。本板VDDA由VDD经L9供给，最低门使用PVD，不启用强制PVM4；只有编译配置`BOARD_VDDA_INDEPENDENT=1`的独立模拟电源变体才加PVM4门，两种配置均核验监测器配置读回。该门只允许ADC取得真实读数，后续电压实测必须通过，见[电源门调查](../Docs/Power_Gate_Investigation_20261230.md)。最低电源门→ADC内核初始化和粗校准→VREFINT/CH0实测VDDA稳定→正式校准及复核→OPAMP/DAC→单端CH5/CH6、VREFINT及CH5差分低速检查→外部时钟两窗→连续DMA→20 ms采样链粗检→暗场基线/噪声标定→切段→100%发射→有光低速检查/新段自检→有光静态基线/噪声标定。开机空管是用户指定约定；两个阶段结果独立；measurement_ready还要求ACTIVE且检测预热/输出就绪。

`AdcStream_Init/IsCoreReady`与`Start`分离；普通诊断可在内核就绪但未采样时运行，不重复校准，VREFINT掩码8，前三通道索引不变；追加差分CH5索引4/掩码16。自动检查用27，不读CH8；差分共模限制VDDA/2±180 mV。每轮执行单端/差分两种校准，正常启动总计4次；维护结束恢复CH5差分，不再重校准。运行中诊断恢复新段，撤销旧结果且不再自动确认空管。真正故障恢复独立复位ADC1，不影响其它DMA通道和DAC。

ADC最终切片校验通过后才发布`driver_sample_stats_t`，由注册的主循环观察者送入纯整数`StartupCal`模块。BUSY不发布，缺口/重复/削顶不能累计成有效窗口；无第二份波形缓存。标定回调不启停外设，结果由应用Service复核供电、段/配置代次及与当前标定阶段匹配的发射状态/配置后提交。观测和默认参数见`s_cal`与`s_startup_config`；调试参数仅命令13验证后应用。

应用对采样、PWM、脉冲、CAN分别做能力检查。台架显式输出只依赖自身硬件条件，不要求暗场通过；测量算法的输出资格仍未实现。关闭PA6用主动GPIO低；切换定时器AF前先装好输出，复位保持期硬件电平仍需实测。完整阶段、预算、错误位及简图见[启动时序检查](../Docs/Startup_Sequence_Audit.md)。

## 验证与联调

先运行只读 `py -3 tools/check_adc_configuration.py`；.ioc/生成代码漏改须报告并等待用户重新生成，不在USER CODE或驱动中覆盖修补。运行 `py -3 tools/selftest_drivers.py`；完整构建后运行 `py -3 tools/check_driver_build.py <elf>`。宿主测试编译真实逻辑及 ADC、时间、脉冲、DAC、PWM、CAN 驱动，仅用窄接口模拟寄存器与 HAL；它不能代替示波器和硬件总线测试。

配置、调试邮箱及上板步骤见 [驱动联调说明](../Docs/Driver_Bringup.md)。开发约定与架构章节对应：ADC/模拟 §3、时间/脉冲 §4、发射 §5、调度/CAN §7、链接分区 §8。

发布目录使用`release/<版本>/.build[/变体]`保存被Git忽略的构建文件；HEX放版本/变体目录，BIN和ELF放其`artifacts/`。验证后运行`tools/package_release.py`打包，仅发布这三类镜像及说明/校验文件；MAP/O/D/LST等不入Git。规则及命令见[发布约定](../release/README.md)。

## 观测与两阶段标定

保留`s_adc.last_diff_uv`、样本/丢样/错误计数、ADC失败原因/阶段，`s_app`保留状态与有效诊断掩码/单个发布时间；不再周期复制OPAMP、ADC、DMA、CAN、供电寄存器。详细原始寄存器使用调试器外设窗口。旧探针字段从结构体删除后，需使用新ELF符号；不修改用户原监视配置或CSV。

`StartupCal_GetResultForPhase(STARTUP_CAL_DARK/LIGHT, ...)`分别读取最近成功结果；`s_cal`显示当前阶段和统计，旧结果不代表当前有效。新增有光阶段15…18见联调说明。普通维护关光/切段；自动有光检查仅在停采状态走明确保光入口，任何故障或取消仍能关闭输出。最终READY后不自动插入通道诊断。

## 双向时间常数标定

`App_Stats`在主循环向StartupCal/HpCal分发同一份有效摘要，各模块只在采集态接收。HpCal最多320个时间桶，私有状态≤5120字节，不重复遍历DMA；整数摘要统计、float分步拟合。阶段19…22管理光源及暗/有光复核，测量全程保持同一采样段；回调不操作外设，也没有新增HAL回调。两方向分别保存，最终有光复核及段/配置/供电代次相同才提交整对valid。命令15 arg0=1在有光READY下确认空管并重测，命令14统一取消。`s_hpcal_config`经验证后取快照；模型失败降级保留原始采样，电气故障/取消撤销有效性。`corner_millihz`仅表示拟合极点，不宣称完整高通传函；检测/逆高通算法尚未接入。

0.3.1 ADC观测精度：`last_diff_uv`直接从未截断的`sum−zero_code×count`使用64位有符号运算换算，并对称舍入到µV；新增`last_mean_q16`保留窗口均值小数，原`last_mean`整数口径保留。此显示分支不回写DMA样本或标定摘要。调查与台架边界见[电压跳变记录](../Docs/ADC_Mean_Voltage_Investigation_20261231.md)。

## 显式校准与Flash维护（0.5.x）

命令15/CAN START共用`App_HighpassRequest`，只在初始化完成且合格READY/100%发射RAW时接受。阶段25/19…22不启停ADC，不改采样率，统计回调沿用同一有效摘要；R²集中阈值0.90。未测τ不影响启动必需掩码，显式失败仍bit25故障灯。数据流持续不代表允许校准时发布弹丸事件：活动标志同时阻止事件发布、调试脉冲和两线维护探测。

0.5.1交叉点使用每方向本次消隐后桶均值的最大/最小值归一化，从本次实测峰值之后按80%→40%→20%顺序找点。默认`tau_spread_percent=0`保留早/晚段τ但允许其不同；10…40才显式开启严格偏差限制。整体τ及Q31仍来自原指数拟合，R²/信噪比/残差/削顶/连续性/末端稳定检查保留。688字节Flash负载新写schema=2，兼容schema=1历史结果且保留旧交叉点口径，不在启动时改写旧记录。

命令16/CAN SAVE是确认空管维护及允许停流的显式动作。688字节持久负载经过语义验证，A/B各6KiB，独立STARTED/COMMITTED双字、序号及双CRC；旧槽保留到下一次复用。初始化只读扫描，不自动格式化/擦写；历史τ在本次背景/工况匹配后采用，旧背景不直接有效。

固化前确认ADC/触发/DMA/脉冲关闭，复核电源和配置、排空/清理通信队列；固化后完整重走静态检查与新段自检。新流开始时清待处理中断，清零并回读16KiB环，重置游标/统计，DMA装好后再启动触发。旧epoch随段变化退休，CAN离线保留本地采样能力。NMI USER CODE只转发本模块受保护数据区ECC，未知NMI安全停机；不在ISR写Flash。

协议、布局、字段、失败路径和台架验收见[控制与Flash](../Docs/Calibration_Control_And_Flash.md)。普通PWM配置保留，斜坡专用接口/参数/状态已删除，历史试验资料不代表现行行为。

## 单光门DSP检测（0.7.3-gate-shadow）

- `AdcStream_SetSamplesObserver()`：仅注册观察者时在同一DMA遍历复制到私有64半字暂存，最终`ValidateView()==BOARD_OK`后同步交付；BUSY/EXPIRED语义与摘要路径一致，跨物理尾部切片连续。`App_Samples`是唯一分发点，`GateApp_OnSamples`只在检测运行且资格有效时喂给`GateDetector`。
- `GateDetector`（无HAL）：`x=2048−raw`，FIR5整数`floor((s+64)/128)`（负数严格floor），W4/W16双窗差放大W比较（保护门限24/16、名义24/36），迟到峰由watermark阻断，同向峰合并/过长越限256点封顶记长扰动，守护反向峰过滤；候选任务最多3、待合并峰8，满时计数overflow并标歧义。精算按阶段经应用注入的历史适配器每次≤64原始点读取，ADC `GetSnapshot→GetView→读取→GetSnapshot→ValidateView`，BUSY重试、EXPIRED失败，不复制整段波形；局部5点中位数、10..90%交点、17点Q14模板（2×17）、内部占比、过渡/跳变/不对称/恢复证据门限全部来自参数包Q格式字段。分类CONFIRMED/SUSPECT/MERGED/REJECTED及稳定拒绝原因；速度仅当包已验收授权且宽度/结果在域内才具正式资格，暂定包只给出候选速度。
- 模式与维护：READY后按版本默认（0.7.x为SHADOW）自动进入，之后维护入口/故障/STOP/OFF统一`GateApp_LeaveMeasurement()`停新事件、清候选任务、取消未发生的脉冲预约、`ShotReport_AbortPending()`退休epoch；OFF不关光不停ADC。命令15/16既有`measurement_ready`（现仅在ACTIVE且预热/输出就绪为1）保留并在ACTIVE中返回BUSY。`GateApp`在SHADOW只更新计数/历史/诊断，ACTIVE才为CONFIRMED（及占序号的SUSPECT/MERGED）保留单调事件序号，SUSPECT/MERGED不发帧形成序号缺口；无epoch时仍可本地GPIO但CAN不补发旧事件。
- 调试命令保留1…16，新增17（arg0=0/1/2 OFF/SHADOW/ACTIVE，初始化中拒绝启用）、18（arg0=暂存revision，仅OFF/无维护校验并原子应用GateProfile，写暂存顺序profile/length/revision/crc32/magic最后）、19（arg0=1确认空管并保存有效GateProfile，不要求τ有效）、20（arg0非零epoch，仅OFF/SHADOW且脉冲/CAN排空，旧epoch退休不复用）。CAN 0x520/0x521 opcode 0x34/0x35/0x36同上语义。
- Flash负载schema3 `GatePackage`（960 B，`schema=3,size=960,flags`可选光学688 B块+有效GateProfile256 B）：新保存命令16携带光学块和当前有效参数包，命令19只要求参数包（τ无效时flags不带光学块，不伪造）；`CalStore_LoadPayload()`按容量/实际长度读取，兼容旧688 B schema1/2只读加载与失败回退另一副本，且回退不降低已观察序号。A/B双槽/页/STARTED/COMMITTED/CRC与NMI规则不变。
- 观测：`s_gate`（mode/epoch/detector_ready/speed_ready/output_ready/measurement_ready、candidate/confirmed/suspect/merged/rejected、sequence_gaps、publish/pulse/speed/overflow/reset/history计数及最近事件）；`s_gatecal`（active_valid/source/provisional/speed_authorized/profile_id/algorithm_id/template_id/optical_assembly_id/flags/crc32/宽度域/持久化状态/暂存revision与有效性）；`gate_event_history[16]`。
- 资源：GateDetector私有状态1632 B（静态断言≤2048 B）；0.7.3增加3项有界待预约队列及故障基线。当前text=81722、data=592、bss=34472 B；检测阶段静态RAM相对旧驱动基线增加4192 B，低于6144 B预算。镜像末址0x08014190，SRAM1预留末址0x200088F8，余14088 B。未修改`.ioc`、Core生成区、链接脚本和旧release。


### 0.7.3审查修复与操作变化

完整对应关系、参数硬边界及回归证据见[审查修复说明](../Docs/Photogate_DSP_40_Review_Fixes.md)。本轮处理审查项1/2/3/4/6/7/8；第5项约11.93小时计数回绕按用户选择暂不修改。

- SHADOW→ACTIVE和新epoch均清旧候选并重新预热；硬件触发位置隔离此前积压和在途数据，不能在新会话重放。建立epoch后先等待detector_ready=1再请求ACTIVE；模式受理后再等待measurement_ready=1。相同模式/epoch保持幂等，不能借重试复活旧候选。
- ACTIVE→SHADOW取消待预约/已预约输出并退休旧epoch。采样错误新增、段/索引缺口、峰/任务/待预约队列溢出统一退出OFF，保留历史；不自动恢复正式输出，不在未知丢发后继续编号。
- 输出BUSY每圈最多重试队首一次、总尝试最多8次；3项队列固定RAM；过期不补发，单路已成功不重复整对预约，CAN在预约终局后报告实际OUTPUT掩码。
- 新观测：s_gate.last_fault（0无/1资格/2采样/3溢出）、pulse_busy_retries、pending_outputs、outputs_aborted。CAN 0x36新增字段号0x046/0x057/0x058/0x059。

## 通信与时钟同步对齐（D0/D1/D2，未发布）

详细协议、主机顺序、验证与剩余项见[通信与时钟同步对齐状态](../Docs/Shot_Timing_Alignment_Status.md)；计划原文见[检测板计划](../Docs/Shot_Timing_Detector_Plan.md)。不改变`.ioc`、采样链、双输出引脚或默认SHADOW。

- **D0**：`SampleClock_Prepare`在硬件清零时保存本段全局基数B并递增代次；`SampleClock_CaptureSnapshot`返回`{ticks,base,generation,local}`。`PulseOut`队列条目携带全局tick+代次，上升CCR/DMA下降比较/ISR延迟检查全部用`(target-B) mod 65536`，校验目标代次、全局提前量与装载后剩余裕量；跨段旧排队/已布防事件计入`stale`并拒绝写入新段。新增`arm_failed`/`arm_late`/`dma_errors`/`stale`计数。
- **D1**：`GateApp`的ACTIVE必须已有非零已确认epoch（`s_gate.epoch==s_shot_report.epoch`）且头帧epoch一致；旧0x20探测经应用注入的`ShotReport_SetEpochRequester`路由至`GateApp_SetEpoch`，不能在comm层绕过换代。`ShotReport_Service`单事件100 ms总截止覆盖TX忙/排空/速度帧等待；维护入口`App_StoreService`先`ShotReport_AbortPending()`+`CanRaw_MaintenanceAbort()`并在总截止内等待应用队列、CanRaw队列和三硬件邮箱清空，再`CanRaw_MaintenanceBoundary()`丢弃陈旧RX/核对状态。新增0x523…0x528固定字节向量与CONFIRMED/SUSPECT/MERGED/REJECTED序号策略测试。
- **D2**（`gate_marker`）：0x520/0x521大端opcode `0x40`能力、`0x41`准备快照、`0x42`布防、`0x43`多帧字段读数、`0x44`取消、`0x45`绑定epoch。仅在READY常亮连续采样、检测OFF、无待处理任务/脉冲、无Flash/诊断/光学校准且供电/时钟合格时准备；快照任务号、来源段、配置/时钟代次、ADC错误基线和供电/时钟/常亮资格。一次仅允许一组在途标记（PulseOut空闲才ARM），双线模式同整数tick预约PA9中心+PA8离开，单线模式只预约PA9；`lead_ticks`限3…5000，`target_q8=target_tick<<8`记录目标、掩码、预约结局；重复同点同参数返回同一结果且不重发，不同参数冲突，未完成时返回BUSY。多帧读数按`(point<<8)|field`从不可变结果快照读取；不经过`ShotReport`、不消耗正式序号、不发0x523头帧。标记结束保持OFF；切SHADOW后进入待绑定，`0x35`建立epoch后`0x45`核对模式SHADOW、epoch一致、segment/config/clock/ADC错误/资格/常亮未变且脉冲空闲才绑定；取消、超时5 s、停流/离开、条件变更或会话退休作废本次标记。无自动周期脉冲；与正式检测/标定共用0x520/0x521版本2封装但使用独立维护应答。

0.7.4已完成原点修复联合验证并独立构建发布，见[时钟原点修复](../Docs/Clock_Pulse_Time_Origin_Fix.md)和[发布镜像](../release/clock-origin-v0.7.4/README.md)。本次未连接或烧写硬件。


## 0.7.4时钟原点修复

`SampleClock`全局累计tick跨段保留；TIM1/TIM15每次Prepare清零时保存本段基数B与新代次。所有GPIO上升CCR和DMA下降比较值使用`(全局目标-B) mod 65536`，ISR按保存的段内上升值检查迟到；不能直接把全局tick低16位当成CNT。队列条目携带时钟代次，旧段目标禁止进入新段CCR。

真实SampleClock+PulseOut逐tick联合模拟确认B=0/2000/100000及16位回绕时延迟均正确；全应用第2采样段、Flash恢复后第4采样段的两路GPIO边沿均对应CAN五帧目标Q8，D2标记通过0x43目标与边沿核对。完整回归130条PASS，ARM独立构建零警告；本版镜像末址0x08015110，SRAM1余12968 B。详细证据和实板验收见[修复说明](../Docs/Clock_Pulse_Time_Origin_Fix.md)。本段内存数据包含当前D0/D1/D2对齐工作树，不能把相对0.7.3的全部增量归因于本次修复。

用户已反馈此前默认参数自检、计数、测速及抗干扰正常；新修复的GPIO绝对时序仍需实板核验。原暂定速度资格、检测参数及约11.93小时计数回绕暂缓项保持原约定。
