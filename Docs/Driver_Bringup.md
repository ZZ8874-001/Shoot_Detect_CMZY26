# 驱动底座联调说明

当前开发版`0.1.2-grouped-metrics`，包含`0.1.1-adc-read-retry`修复。ADC快照竞争BUSY与窗口过期分开处理，仍待烧板复测。模块观测量由`s_adc`、`s_pulse`、`s_can`、`s_analog`、`s_emitter`、`s_app`分组；Ozone表达式格式为`s_adc.read_dropped`。证据与复现见[ADC drop调查](ADC_Drop_Investigation_20261228.md)。检测/测速、CAN业务协议和Flash持久化尚未实现；固件版本和构建信息保留在只读镜像区。

## 配置与启动

- 内核 80 MHz；ADC 40 MHz、12 位、CH8 单 rank、12.5 周期，4x 硬件过采样右移 2；TIM2_TRGO 每 10 µs 触发一组，DMA2_CH3 Request 0 以半字循环搬运平均结果。
- TIM2 ETR `/2`、Filter=0、PSC=0、ARR=99、CCR2=50；TIM1 用 ITR1 数采样节拍，溢出经 TRGO 推动 TIM15 ITR0。当前用户生成配置的 MSM=Enable 可保留，驱动检查有效计数链与分频，具体同步偏移需实测。
- 双路脉冲：中心 PA9/CH2，离开 PA8/CH1；比较 DMA 分别为 DMA1_CH3/CH2、Request 7、Memory→Peripheral、单次半字。
- DAC 初始化为 2048 后保持开启，更新门限不重启、不等待；模拟建立状态保守使用 1 ms 截止时间，主循环继续运行。COMP2 默认不启用。
- TIM16 PSC=79、1 µs 配置分辨率，发射上电默认关闭。启用前必须配置有效周期／高电平时间；运行中更新成组预装载，不等待更新事件。关闭会强制低并停止 TIM16，随后重新启用从新周期起步。
- CAN 正常模式、1 Mbit/s、81.25% 采样点、自动重传及 Bus-Off 恢复。无主动帧、无回显、无业务协议。
- 原生成区仍可保留 DAC/TIM16 的 DMA 描述，驱动不启动它们；常开 DAC 与启用 DMA 相互独立。

初始化顺序为输出置低、配置核验、DAC 常开与 CAN 启动、OPAMP 建立、ADC 校准、至少 4 ADC 周期等待、ADC Ready、定时器预装载清标志、DMA 预备，最后从高位到低位启动 TIM15/TIM1/TIM2。ADC 校准与启停通过主循环状态机推进，每阶段超时 10 ms；运行时没有 HAL_Delay 或等待转换的循环。

上电稳定运行后统计约 20 ms 内的采样量，并以 HSI 毫秒时基检查约 100 kS/s，容许 ±10% 的粗检误差；失败停止采样并记故障。它只核验采样链，不证明空管、光学响应或系统已经具备正式检测条件。

## 调试变量

| 标量 | 含义／正常预期 |
|---|---|
| `s_app.state` | 0 停止、1 校准、2 采样运行、3 正在停止、4 维护、5 预留、6 故障 |
| `s_app.faults`、`s_app.fault_history` | 当前故障与历史故障位；ADC 故障 bit19，开机速率失败 bit20 |
| `s_app.boot_status`、`s_app.boot_samples` | 0 待检查、1 粗检通过、2 失败；20 ms 约 2000 点 |
| `s_adc.config_faults` | bit0 内核时钟、bit1 ADC、bit2 ADC DMA、bit3 TIM2、bit4 级联、bit5 脉冲 DMA、bit6 CAN、bit7 Flash、bit8 PWM；应为 0 |
| `s_adc.samples`、`s_adc.trigger_ticks` | 已消费样本累计数与本段触发数；每段丢弃首组，累计计数按 32 位自然回绕 |
| `s_adc.segment`、`s_adc.first_invalid` | 启动／恢复次数及丢弃首组累计数 |
| `s_adc.dma_pending` | 历史命名，实际是半满/全满通知累计数，不是待处理数或丢样数；100 kS/s、8192点环时合计约24.414次/秒，正常应持续增长 |
| `s_adc.last_min/max/mean/rms/count` | 最近至少 256 点统计；RMS 为去均值噪声，单位为 12 位 ADC 码，整数向下取整 |
| `s_adc.poll_max_us`、`s_adc.slice_max_us`、`s_app.loop_max_us` | 最大检查间隔、消费切片时长、整圈主循环间隔；目标检查间隔 ≤250 µs |
| `s_adc.overruns/dma_errors/clock_errors/read_dropped/window_expired` | 数据流、连续性和历史窗口计数，正常负载应无新增 |
| `s_adc.snapshot_busy`、`s_adc.read_retries` | 快照竞争/消费重试次数，允许增长，不表示丢样；BUSY不推进消费位置 |
| `s_adc.read_overwritten` | 因覆盖或覆盖裕量不足丢弃的样本数，正常负载应为0 |
| `s_adc.dma_written`、`s_adc.consumer_pos`、`s_adc.backlog_max` | 本段生产/消费位置的低32位及积压峰值；可判断消费者是否长期落后 |
| `s_pulse.scheduled/risen/completed/late/conflicts/dropped/errors/queue_peak` | 预约、硬件边沿处理与拒绝统计 |
| `s_analog.dac_code/updates`、`s_analog.comparator_enabled` | DAC 码值、更新次数与比较器启用状态 |
| `s_emitter.enabled/period_us/high_us` | 发射启用及目标 PWM 参数 |
| `s_can.rx_frames/tx_frames/*_dropped/errors/last_error/bus_off/tx_timeouts` | 原始帧收发与错误状态 |

PB0 运行常亮，故障/Bus-Off 100 ms 翻转，其余状态 500 ms 翻转；PB1 只在调用确认事件或灯测试时亮 200 ms。开机不会模拟确认事件点灯。

## 调试邮箱

在调试器先写 `s_app.arg0/arg1`，**最后写 `s_app.command`**。主循环取走命令并归零，结果写 `s_app.command_result`：0 成功受理、1 忙、2 参数错误、3 未就绪、4 过期、5 队满、6 冲突、7 失败。ADC 启停和维护是异步任务，受理后还需看状态/诊断结果。

| command | arg0 | arg1 | 功能 |
|---:|---|---|---|
| 1 | — | — | 故障后显式恢复采样，新段重新对齐 |
| 2 | 通道掩码：CH5=1、CH6=2、CH8=4 | — | 维护诊断；7 读取三通道，返回到 `s_app.diag_ch5/ch6/ch8/result` |
| 3 | DAC 码 0–4095 | — | 门限非阻塞更新，DAC 保持开启 |
| 4 | 周期 µs，2–65536 | 高电平 µs，≤周期且≤65535 | 仅配置 PWM，不自动启用 |
| 5 | — | — | 显式启用 PWM，仅允许采样运行且开机粗检通过时 |
| 6 | — | — | 关闭发射，强制 DIM 低 |
| 7 | 输出：0 离开 PA8、1 中心 PA9 | 距现在的 tick，3–5000 | 预约一个 50 µs 脉冲；忙则下一次重新提交 |
| 8 | 0 关闭、非零开启 | — | COMP2 启停，DAC 始终保持开启 |
| 9 | — | — | 停采，不自动恢复 |
| 10 | — | — | 停止态重新启动采样 |
| 11 | — | — | PB1 的 200 ms 确认指示测试 |
| 12 | 11位标准帧ID | 4字节数据，小端打包 | 只发送本次显式请求的CAN测试帧，DLC=4 |

命令邮箱位于`s_app.command/arg0/arg1/command_result`。采样诊断、采样质量与实时统计分别在`s_adc`，输出预约统计在`s_pulse`，原始总线统计在`s_can`，模拟门限在`s_analog`，发射参数在`s_emitter`。完整字段可由各模块头文件与`SD_dbg.jdebug.user`监视项查看。

暂停内核会制造数据缺口。避免在采样中长时间打断点后将旧段结果当作有效；检查故障并使用命令1恢复。所有驱动业务接口主循环专用，不从调试器直接调用函数。

## 台架步骤与判据

1. 在 MCU PA15 测 20 MHz、PB3 测 100 kHz/50%；检查启动无多余触发，`s_adc.config_faults=0`、开机速率通过。DAC 保持开启，PA6 默认低。
2. 固定光输入观察至少 256 点的均值、范围和噪声。比较关闭/4x 过采样时应分别重生成并启动新段；不运行时在线改过采样。4x 一组约占 2.5 µs，100 k 输出/s 不变；有效采样时间偏移以参考信号标定。
3. 连续采样至少跨 DMA 环、TIM1 655.36 ms 回绕；长时测试覆盖 32 位约 11.93 小时回绕。主机自测已覆盖模回绕运算，实际级联时序尚待硬件确认。
4. 使用命令7分别与同时预约两路，在 X1/MCU 引脚测 50 µs 脉宽；扫低16位回绕附近的起止沿、满队列、重叠和逾期请求。错误不得补发脉冲。
5. 命令2读取三通道，确认维护取消在途输出、发射回低、DAC 仍开启、诊断结束恢复 CH8/4x/循环 DMA，`segment` 增加；缺少受控光学激励时不得声称极性验证通过。
6. 已验证发射板工作点后，用命令4/5启用 PWM，运行中成组改变周期和占空比，确认无混合参数周期及明显主循环停顿。DAC 改门限时检查输出连续、比较器按建立期限后再读。
7. 接有终端和可 ACK 的 1 Mbit/s CAN 总线；检查接收、命令12显式发送测试帧、100 ms 无 ACK 超时、Bus-Off 恢复。RX/TX 队列满时只计数丢弃，不阻塞采样。叠加双路脉冲与总线负载后，记录最坏检查间隔、切片耗时、样本/输出错误和丢弃计数。
8. 暂停或移除外部时钟，最迟约 2 ms 无样本进展后失效当前段、输出回低。恢复时钟并显式请求恢复，新段首组舍弃，不复用旧预约。

0.1.2复测：先在调试器确认`g_firmware_version`，连续运行至少90秒（超过原记录约84.6秒）。允许`s_adc.snapshot_busy/read_retries`增加，`s_adc.read_dropped/read_overwritten`应保持0，overrun/DMA/clock错误应保持0；segment不变。Watch按1 Hz分别读取，不是原子快照，生产和消费计数的即时差值只用于观察趋势。

用户旧记录中CH8的min/max/mean全部4095，是满量程读数，不能用RMS=0证明模拟噪声很低。软件误丢弃修复后，应以CH5/CH6/CH8维护诊断和引脚电压核查独立调查模拟范围。

`DMApending`判读：4096点触发一次半满，8192点触发一次全满，再循环。任一边界间隔40.96 ms，同类回调各约12.207次/秒，合计`2×100000/8192=24.414`次/秒。4x过采样组只向DMA发布一个平均值，DMA数据吞吐为200,000字节/秒。这个计数持续增长表明边界通知在发生，不能据此认定丢样或DMA速度不足；应结合`read_dropped/read_overwritten`、overrun/DMA错误及积压峰值判断。

默认检测算法尚未接入，原始数据视图、门限、脉冲与 CAN API 是后续接入点。物理中心/离开固定延迟、模拟群延迟、光学极性、实际降噪量和最坏脉冲误差均尚未实测。
