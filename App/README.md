# 驱动底座约定

当前阶段完成硬件驱动及采样数据流，尚无发弹检测、测速、CAN 业务协议或 Flash 写入。上电不会自动启用红外发射、发送 CAN 数据或产生测量脉冲。

## 分层与构建

| 路径 | 职责／命名前缀 |
|---|---|
| `board.h`、`bsp/board.c` | 外设句柄的手写 `extern` 唯一入口、板级常量、配置检查；`Board_` |
| `bsp/adc_stream.*` | ADC/DMA 状态机、历史窗口、采样统计、维护诊断；`AdcStream_` |
| `bsp/sample_clock.*` | TIM1/TIM15 级联及一致快照；`SampleClock_` |
| `bsp/pulse_out.*` | 共用 TIM1 的独立双路脉冲；`PulseOut_` |
| `bsp/analog_out.*`、`bsp/emitter_pwm.*`、`bsp/board_led.*` | 门限、比较器、发射 PWM 和板灯 |
| `bsp/driver_logic.*` | 不依赖 HAL 的游标、窗口、队列及整数运算；`DriverLogic_` |
| `comm/can_raw.*` | 标准数据帧的有界收发队列；`CanRaw_` |
| `app/main_app.*` | 启动、调度、状态和调试邮箱；`App_` |

依赖方向：`app → comm/bsp → HAL`。后续 `detect` 只依赖采样数据接口，不依赖 CAN。include guard 使用 `APP_<文件名大写>_H`；类型以 `_t` 结尾；私有状态 `static`，供调试器导出的观测量为唯一命名的 `s_<模块>_*` 标量。注释说明决策原因。

新增源文件必须在根目录 `app.mk` 显式登记，文件名全局唯一。CubeMX 重生成后检查 Makefile 的 `-include app.mk` 位于 C_INCLUDES 之后、CFLAGS/OBJECTS 之前；检查 `main.c` USER CODE 中的 `App_Init()`、`App_Loop()` 和 TIM7 节拍入口。

## 外设与回调归属

| 资源／回调 | 唯一所有者 | 规则 |
|---|---|---|
| ADC1、DMA2_CH3 Request 0 | `adc_stream` | CH8 单 rank、4x 右移 2、100 k 输出/s、循环 DMA，16 KiB SRAM1 |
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

同一驱动模块只导出一个命名观测结构：`s_adc`、`s_pulse`、`s_can`、`s_analog`、`s_emitter`、`s_app`。Ozone表达式采用结构成员形式，例如 `s_adc.read_dropped`、`s_pulse.completed`、`s_can.rx_frames`，不再为同一模块增加逐项裸全局。所有文件级私有可变状态也归入模块命名的私有结构。ADC DMA缓冲仍单独放置在16 KiB对齐的NOLOAD区，避免改变采样环布局。当前开发镜像版本为`0.1.2-grouped-metrics`。

## 数据与时间接口

`AdcStream_GetSnapshot()` 的 `written` 为该采样段已经提交的样本数；位置使用半开区间 `[first, first+count)`，0 号槽的首组结果丢弃。每次启动／恢复都增加 `segment`，不同段的样本序号不能直接相减。

窗口步骤：取得快照 → `AdcStream_GetView()` → 读取最多64点 → 再取得快照 → `AdcStream_ValidateView()` → 仅`BOARD_OK`时提交结果。视图最多两段`const volatile uint16_t *`，不复制整窗；保护裕量32点，地址不能长期保存。获取与完成校验均重新读取硬件游标；`BOARD_BUSY`只表示计数快照竞争，必须保留消费游标并由下一主循环重试。`BOARD_EXPIRED`表示覆盖/覆盖裕量不足，才可计数并跳过该切片。原`AdcStream_ViewStillValid()`保留为兼容查询，但false包含忙，不能用它决定丢样。

`s_adc.snapshot_busy`记录快照竞争次数，`s_adc.read_retries`记录消费重试次数；它们允许正常增长。`s_adc.read_overwritten`记录因覆盖或保护裕量不足丢弃的点数，`s_adc.read_dropped`为消费丢弃总点数。`s_adc.dma_written`和`s_adc.consumer_pos`为本段低32位生产/消费位置，`s_adc.backlog_max`为消费积压峰值。不要把重试计数解释成DMA丢样。`0.1.1`修复及`0.1.2`结构整理证据见[ADC drop调查](../Docs/ADC_Drop_Investigation_20261228.md)。

`SampleClock_Capture()` 读取低位—高位—低位，若低位变化或位于 0/65535，返回忙。硬件 32 位每约 11.93 小时回绕；主循环按模差扩展 64 位，必须在一圈内持续读取。测量时间单位 10 µs；`view.trigger_tick` 是该窗口首个样本所属触发时刻，尚未加过采样组有效采样点偏移、模拟群延迟或物理标定。时间只在采样运行期间推进，维护停钟不算入会话计时，跨段不可声称连续测量。

`PulseOut_Schedule()` 只接受当前时间未来 3–5000 tick 内的绝对目标；每路总在途深度 8，脉宽固定 5 tick，脉冲之间至少留 3 tick 装载裕量。过期不补发；所有驱动只能从主循环调用，名称含 `OnCompare` 及 HAL 回调的入口除外。

`CanRaw_Send()` 只入队；`CanRaw_Service()` 每圈最多提交一帧；`CanRaw_Receive()` 每次取一帧。标准 ID 0–0x7FF、DLC 0–8；RX/TX 各 16 槽，满则拒绝或丢弃并计数；FIFO0 接收所有标准数据帧，无业务 ID 分配。默认应用只排空 RX 并记录最后 ID，不自动回显。

## 验证与联调

运行 `py -3 tools/selftest_drivers.py`；完整构建后运行 `py -3 tools/check_driver_build.py <elf>`。宿主测试编译真实逻辑及 ADC、时间、脉冲、DAC、PWM、CAN 驱动，仅用窄接口模拟寄存器与 HAL；它不能代替示波器和硬件总线测试。

配置、调试邮箱及上板步骤见 [驱动联调说明](../Docs/Driver_Bringup.md)。开发约定与架构章节对应：ADC/模拟 §3、时间/脉冲 §4、发射 §5、调度/CAN §7、链接分区 §8。
