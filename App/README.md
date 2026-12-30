# 驱动底座约定

当前阶段完成硬件驱动、采样数据流、按真实依赖启动及暗场基线/噪声标定，尚无发弹检测、测速、CAN业务协议或Flash写入。上电不会自动启用红外发射、发送 CAN 数据或产生测量脉冲。

当前0.1.9提供默认关闭的`APP_ANALOG_CHECK_BYPASS`（`startup_config.h`，构建可用`ANALOG_CHECK_BYPASS=1`覆盖）。旁路仍完成供电资格和一帧模拟诊断，但忽略参考/输入/差分/共模及稳定窗，转时钟检查→DMA→采样自检→RAW；不提交暗场，也不设置analog_ready。新增状态和被旁路项归入`s_app`；详见[宏旁路](../Docs/Analog_Check_Bypass.md)。默认版和旁路版必须使用独立构建目录。

## 分层与构建

| 路径 | 职责／命名前缀 |
|---|---|
| `board.h`、`bsp/board.c` | 外设句柄的手写 `extern` 唯一入口、板级常量、配置检查；`Board_` |
| `bsp/adc_stream.*` | ADC内核/连续采样分离、历史窗口、有效摘要和32点诊断；`AdcStream_` |
| `bsp/board_boot.*`、`bsp/power_monitor.*` | 早期GPIO/复位/MX证据、最低电源门与实测资格；`Board_`、`PowerMonitor_` |
| `detect/startup_cal.*`、`startup_config.*` | 纯整数暗场标定及参数默认值/校验；`StartupCal_`、`StartupConfig_` |
| `bsp/sample_clock.*` | TIM1/TIM15 级联及一致快照；`SampleClock_` |
| `bsp/pulse_out.*` | 共用 TIM1 的独立双路脉冲；`PulseOut_` |
| `bsp/analog_out.*`、`bsp/emitter_pwm.*`、`bsp/board_led.*` | 门限、比较器、发射 PWM 和板灯 |
| `bsp/driver_logic.*` | 不依赖 HAL 的游标、窗口、队列及整数运算；`DriverLogic_` |
| `comm/can_raw.*` | 标准数据帧的有界收发队列；`CanRaw_` |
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
| `HAL_TIM_PeriodElapsedCallback` | `Core/Src/main.c` | TIM7 保持 HAL_IncTick，再转给应用节拍标记 |

生成区保留的 DAC DMA2_CH4 和 TIM16 DMA1_CH6 句柄本版不启动，不构成运行时 DMA 负载；TIM6_DAC IRQ 在运行时关闭。无需为保持 DAC 开启而启动 DMA。

同一驱动模块只导出一个命名观测结构：`s_adc`、`s_pulse`、`s_can`、`s_analog`、`s_emitter`、`s_app`、`s_board`、`s_power`、`s_clock`、`s_cal`。Ozone表达式采用结构成员形式，例如 `s_adc.read_dropped`、`s_pulse.completed`、`s_can.rx_frames`，不再为同一模块增加逐项裸全局。所有文件级私有可变状态也归入模块命名的私有结构。ADC DMA缓冲仍单独放置在16 KiB的NOLOAD区，避免改变采样环布局。当前开发镜像版本为`0.1.9-analog-check`或`0.1.9-analog-bypass`。

## 数据与时间接口

`AdcStream_GetSnapshot()` 的 `written` 为该采样段已经提交的样本数；位置使用半开区间 `[first, first+count)`，0 号槽的首组结果丢弃。每次启动／恢复都增加 `segment`，不同段的样本序号不能直接相减。

窗口步骤：取得快照 → `AdcStream_GetView()` → 读取最多64点 → 再取得快照 → `AdcStream_ValidateView()` → 仅`BOARD_OK`时提交结果。视图最多两段`const volatile uint16_t *`，不复制整窗；保护裕量32点，地址不能长期保存。获取与完成校验均重新读取硬件游标；`BOARD_BUSY`只表示计数快照竞争，必须保留消费游标并由下一主循环重试。`BOARD_EXPIRED`表示覆盖/覆盖裕量不足，才可计数并跳过该切片。原`AdcStream_ViewStillValid()`保留为兼容查询，但false包含忙，不能用它决定丢样。

`s_adc.snapshot_busy`记录快照竞争次数，`s_adc.read_retries`记录消费重试次数；它们允许正常增长。`s_adc.read_overwritten`记录因覆盖或保护裕量不足丢弃的点数，`s_adc.read_dropped`为消费丢弃总点数。`s_adc.dma_written`和`s_adc.consumer_pos`为本段低32位生产/消费位置，`s_adc.backlog_max`为消费积压峰值。不要把重试计数解释成DMA丢样。`0.1.1`修复及`0.1.2`结构整理证据见[ADC drop调查](../Docs/ADC_Drop_Investigation_20261228.md)。

`SampleClock_Capture()` 读取低位—高位—低位，若低位变化或位于 0/65535，返回忙。硬件 32 位每约 11.93 小时回绕；主循环按模差扩展 64 位，必须在一圈内持续读取。测量时间单位 10 µs；`view.trigger_tick` 是该窗口首个样本所属触发时刻，尚未加过采样组有效采样点偏移、模拟群延迟或物理标定。时间在采样或采样前时钟探测期间推进，维护停钟期间不推进，跨段不可声称连续测量；有效样本映射仍使用各段 run_start_ticks。

`PulseOut_Schedule()` 只接受当前时间未来 3–5000 tick 内的绝对目标；每路总在途深度 8，脉宽固定 5 tick，脉冲之间至少留 3 tick 装载裕量。过期不补发；所有驱动只能从主循环调用，名称含 `OnCompare` 及 HAL 回调的入口除外。

`CanRaw_Send()` 只入队；`CanRaw_Service()` 每圈最多提交一帧；`CanRaw_Receive()` 每次取一帧。标准 ID 0–0x7FF、DLC 0–8；RX/TX 各 16 槽，满则拒绝或丢弃并计数；FIFO0 接收所有标准数据帧，无业务 ID 分配。默认应用只排空 RX 并记录最后 ID，不自动回显。

`CanRaw_Init()`返回`BOARD_OK`仅表示异步启动请求已受理；在`CanRaw_IsReady()`之前收发返回未就绪。Service以寄存器确认总线同步，不调用带10 ms忙等的HAL_CAN_Start；超过1秒置启动故障，仍继续观察迟到就绪，恢复后清当前bit17而保留历史。CAN允许离线，不参与本地ADC初始化/校准/采样/暗场标定门；CAN故障另报communication_faults，不触发本地致命灯态。HAL监听态只在INAK/SLAK均清零后提交；回调仍归`can_raw`。启动阶段错误快照写`s_can.startup_*`、`failure_*`；原`s_can.errors/last_error`只累计运行时IRQ错误，不能排除初始化失败。

## 启动与恢复依赖

不再使用2 s统一空等。本板VDDA由VDD经L9供给，最低门使用PVD，不启用强制PVM4；只有编译配置`BOARD_VDDA_INDEPENDENT=1`的独立模拟电源变体才加PVM4门，两种配置均核验监测器配置读回。该门只允许ADC取得真实读数，后续电压实测必须通过，见[电源门调查](../Docs/Power_Gate_Investigation_20261230.md)。最低电源门→ADC内核初始化和粗校准→VREFINT/CH0实测VDDA稳定→正式校准及复核→OPAMP/DAC→单端CH5/CH6、VREFINT及CH5差分低速检查→外部时钟两窗→连续DMA→20 ms采样链粗检→暗场基线/噪声标定。开机空管是用户指定的使用约定；暗场结果只对应发射关闭，measurement_ready恒0。

`AdcStream_Init/IsCoreReady`与`Start`分离；普通诊断可在内核就绪但未采样时运行，不重复校准，VREFINT掩码8，前三通道索引不变；追加差分CH5索引4/掩码16。自动检查用27，不读CH8；差分共模限制VDDA/2±180 mV。每轮执行单端/差分两种校准，正常启动总计4次；维护结束恢复CH5差分，不再重校准。运行中诊断恢复新段，撤销旧结果且不再自动确认空管。真正故障恢复独立复位ADC1，不影响其它DMA通道和DAC。

ADC最终切片校验通过后才发布`driver_sample_stats_t`，由注册的主循环观察者送入纯整数`StartupCal`模块。BUSY不发布，缺口/重复/削顶不能累计成有效窗口；无第二份波形缓存。标定回调不启停外设，结果由应用Service复核供电、段/配置代次及发射关闭状态后提交。观测和默认参数见`s_cal`与`s_startup_config`；调试参数仅命令13验证后应用。

应用对采样、PWM、脉冲、CAN分别做能力检查。台架显式输出只依赖自身硬件条件，不要求暗场通过；测量算法的输出资格仍未实现。关闭PA6用主动GPIO低；切换定时器AF前先装好输出，复位保持期硬件电平仍需实测。完整阶段、预算、错误位及简图见[启动时序检查](../Docs/Startup_Sequence_Audit.md)。

## 验证与联调

先运行只读 `py -3 tools/check_adc_configuration.py`；.ioc/生成代码漏改须报告并等待用户重新生成，不在USER CODE或驱动中覆盖修补。运行 `py -3 tools/selftest_drivers.py`；完整构建后运行 `py -3 tools/check_driver_build.py <elf>`。宿主测试编译真实逻辑及 ADC、时间、脉冲、DAC、PWM、CAN 驱动，仅用窄接口模拟寄存器与 HAL；它不能代替示波器和硬件总线测试。

配置、调试邮箱及上板步骤见 [驱动联调说明](../Docs/Driver_Bringup.md)。开发约定与架构章节对应：ADC/模拟 §3、时间/脉冲 §4、发射 §5、调度/CAN §7、链接分区 §8。

发布目录使用`release/<版本>/.build[/变体]`保存被Git忽略的构建文件；HEX放版本/变体目录，BIN和ELF放其`artifacts/`。验证后运行`tools/package_release.py`打包，仅发布这三类镜像及说明/校验文件；MAP/O/D/LST等不入Git。规则及命令见[发布约定](../release/README.md)。

## OPAMP与采样故障观测

0.1.7只增加证据，不在线修改PGA。`s_adc.opamp_*`每毫秒读回实际CSR，与初始化期望按有效位比较；PGA=2不是PA0/PA1的差模增益。ADC诊断以completed_mask标识32点已完成通道，应用只更新有效字段并保留各通道时间；VREFINT单通道不再把CH5/6/8清0。ADC首次进入故障时在清理前保存原因、CNT/CNDTR及ADC/DMA/OPAMP状态，同一故障的迟到IRQ不能覆盖原因。详见[调查与字段](../Docs/OPAMP_Input_Routing_Investigation.md)。
