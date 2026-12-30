# 驱动与暗场启动联调说明

当前固件 `0.1.9-analog-check` / `0.1.9-analog-bypass`。新增默认关闭的`APP_ANALOG_CHECK_BYPASS`，开启后读取一帧诊断即跳过模拟验收与暗场、继续采样自检进入RAW；仍保留供电/ADC/时钟/DMA条件，详见[宏旁路说明](Analog_Check_Bypass.md)。主采样为PA0−PA1的CH5差分，OPAMP保持Follower，CH8不参与自动流程。[差分对齐说明](ADC5_Differential_Alignment.md)。本轮仅本地编译/寄存器模拟，未连接板卡或调试器。

[初始化完整说明](Startup_Sequence_Audit.md) · [时序SVG](Images/Initialization_Timing.svg) · [发布文件说明](../release/analog-bypass-20261231/README.md)

## 当前配置与启动

- 内核80 MHz，ADC同步40 MHz、12位、CH5差分单rank/12.5周期、4x过采样右移2；TIM2_TRGO每10 µs触发一组，DMA2_CH3 Request0循环写8192个半字，16 KiB SRAM1。零差分约2048；近似差分µV=(码−2048)×VDDA_mV×1000/2048，极性为PA0参考−PA1 TIA。
- TIM2 ETR由20 MHz输入/2、PSC0、ARR99、CCR2=50；TIM1/TIM15硬件级联计采样触发。PA9/CH2中心、PA8/CH1离开，比较DMA1_CH3/CH2 Request7。
- 取消统一2 s启动空等：最低电源条件→ADC单端/差分粗校准→VREFINT实测VDDA稳定→单端/差分正式校准和复核→OPAMP/DAC→低速PA0/PA1/VREFINT/CH5差分检查→两个时钟窗口→连续DMA→20 ms采样自检→约1 s暗场统计。共模要求VDDA/2±180 mV；CH8不参与自动检查。
- 默认开机空管、发射关闭；只形成含环境光的背景基线/噪声，`measurement_ready=0`。不实现有光检测/测速、CAN业务协议或Flash写入。
- CAN正常模式1 Mbit/s、81.25%采样点、自动重传/Bus-Off恢复；允许离线。CAN失败不停止本地采样和标定。MX失败看`s_board`，异步同步失败看`s_can.failure_*`。
- DAC在实测供电稳定后预写2048并开启，此后保持开启；门限更新不重启、不忙等。COMP2默认关闭，DAC和比较器各有独立建立期限。
- PA6关闭时用GPIO主动输出低，启用前装好TIM16再切AF14；TIM16 PSC79、1 µs配置分辨率，运行中UDIS保护ARR/CCR成组预装载。PA8/PA9比较输出准备好后切AF1。

## 关键观测

观测量按模块结构分组：`s_board/s_power/s_clock/s_adc/s_cal/s_app/s_can/s_pulse/s_analog/s_emitter`。Ozone使用例如`s_adc.read_dropped`；原用户监视配置未被本轮改写，新结构可手工添加。

| 字段 | 判读 |
|---|---|
| `g_firmware_version` | `0.1.9-analog-check`默认检查 / `0.1.9-analog-bypass`宏旁路 |
| `s_app.analog_bypass_enabled/analog_bypass_active` | 编译宏值/当前检查任务已实际旁路；旁路后analog_ready、dark_cal_valid仍0 |
| `s_app.analog_check_faults/analog_bypassed_faults` | 最近模拟检查未满足项/本次开机实际旁路项累计；0x01参考、0x02单端护栏、0x04差分护栏、0x08共模、0x10稳定窗未满足 |
| `s_app.startup_stage` | 0等最低供电、1 ADC内核、2测供电、3正式校准、4复核供电、5前端使能、6模拟检查、7时钟、8开流、9速率自检、10暗场累计、11 DARK_READY、12 RAW、13停止、14故障 |
| `s_app.hardware_ready/analog_ready/dark_cal_valid/measurement_ready` | 四项分开，暗场正常为1/1/1/0 |
| `s_app.ready_mask/pending_mask` | bit0实测供电、1内核、2前端、3时钟、4数据流自检、5模拟检查、6暗场结果、7 DAC建立；全齐0xFF/0，CAN不参与 |
| `s_app.local_faults/communication_faults/faults/fault_history` | 本地、通信、合并当前、历史；CAN离线bit17可以存在而不阻止DARK_READY |
| `s_app.vdda_mv/reference_mv` | 最近低速测量的VDDA与PA0参考电压，mV |
| `s_app.boot_status/boot_samples` | 0未完成当前段检查、1通过、2失败；20 ms约2000个消费点 |
| `s_app.reset_csr`、`s_board` | 最早复位原因/芯片修订/BOR配置/MX阶段和失败证据；BOR位只是读出，没有写option bytes |
| `s_app.startup_elapsed_ms/stage_elapsed_ms` | 首次DARK_READY用时/当前阶段用时；前者成功后冻结 |
| `s_power.minimum_ready/qualified/vdda_mv/timeouts/generation` | 最低门与实测资格分开；本板最低门使用PVD，独立VDDA变体才强制PVM4；最低门不证明3.3 V稳定 |
| `s_power.cr2/status_gate_mask/blocking_flags/config_valid` | 监测配置读回/门控掩码/实际阻止位/配置有效；默认门控掩码0x0800、配置有效1 |
| `s_power.vdda_independent/pvm4_enabled` | 本板默认0/0；独立模拟电源变体为1/1 |
| `s_clock.probe_state/consecutive/probe_ticks/probe_ms` | 0未开始、1探测、2通过、3超时仍观察；10 ms正常约1000 tick，要求连续两窗 |
| `s_adc.core_ready/calibrations/calibration_factor/resets` | ADC就绪/ADCAL总次数/完整CALFACT/独立复位次数；正常启动4次，single=2、differential=2 |
| `s_adc.calibrations_single/differential/calibration_factor_single/differential` | 两种模式独立计数和因子；普通维护不会增加 |
| `s_adc.stream_channel/stream_differential/adc_difsel/last_diff_uv` | 主流5/1、实际DIFSEL读回、最近原始平均码对应的近似差分µV |
| `s_app.diag_diff5/diag_diff_uv/diag_diff5_ms/common_mode_mv/common_mode_ok` | 差分诊断码/µV/时间；最近单端诊断共模及±180mV判定，不是实时共模监测 |
| `s_adc.opamp_csr/opamp_mode/opamp_pga_gain/opamp_vm_sel/opamp_vp_sel/opamp_config_matches` | Follower预期CSR约0x8000000D、mode=3、gain=0、vp=0、matches=1；跟随器忽略VM选择，不代表差分主信号 |
| `s_app.diag_requested_mask/diag_valid_mask/diag_*_ms/diag_opamp_csr` | 最近诊断的请求/有效通道、各通道最近有效发布时间与CSR；未测字段保留旧值，不再覆盖0 |
| `s_adc.fault_reason/fault_*` | 停钟/关闭DMA之前首个故障原因及寄存器；后续IRQ不覆盖，完整枚举见OPAMP调查 |
| `s_adc.segment/first_invalid` | 每次启动/维护恢复增加段号并丢弃首组，跨段不连续 |
| `s_adc.diagnostic_groups/diagnostic_discarded` | 低速诊断转换组/保护丢弃，与DMA丢样不同 |
| `s_cal.status/reason/valid/job_id/generation` | 状态0空闲、1累计、2候选、3有效、4失败、5取消；valid单独表示结果仍适用 |
| `s_cal.windows/accepted_points/resets/elapsed_ms` | 连续窗口、接受点数、重置次数和共享任务用时 |
| `s_cal.baseline_q16/rms_q8/minimum/maximum` | 最近成功背景统计；分别除65536/256换算ADC码 |
| `s_adc.samples/trigger_ticks/dma_written/consumer_pos/backlog_max` | 消费累计、本段节拍/生产/消费位置/积压峰值 |
| `s_adc.last_min/max/mean/rms/count` | 最近至少256点快速统计；其整数RMS与高精度暗场RMS不是同一发布口径 |
| `s_adc.overruns/dma_errors/clock_errors/read_dropped/read_overwritten` | 连续运行正常不应新增 |
| `s_adc.snapshot_busy/read_retries` | 快照竞争及重试可增长，不表示丢样 |
| `s_can.startup_state/startup_stage/startup_error/failure_*` | CAN当前状态、失败原因/快照，保持原始CAN调查语义 |

应用新增故障位：bit21=`0x200000`电源等待超时；bit22=`0x400000`前端检查/暗场任务超时或无效；bit23=`0x800000`外部时钟探测超时。bit17=`0x20000`仍为通信初始化故障，bit19 ADC故障、bit20采样速率自检失败。CAN错误不能用作本地ADC未就绪的证据。

PB0：本地错误100 ms翻转，暗场有效常亮，其余500 ms翻转；CAN离线不单独触发致命快闪。PB1仍是显式确认事件200 ms指示。

## 调试邮箱

仅未来连接调试器时使用：先写`s_app.arg0/arg1`，最后写`s_app.command`。主循环清零命令并写结果：0受理、1忙、2参数错误、3未就绪、4过期、5队满、6冲突、7失败。不要从调试器直接调用业务函数。

| command | arg0 | arg1 | 行为 |
|---:|---|---|---|
| 1 | — | — | ADC故障后恢复内核并重新测供电/前端；不再默认空管自动标定 |
| 2 | 单端CH5=1、CH6=2、CH8=4、VREFINT=8、差分CH5=16 | — | 各32点；27不含CH8，31读全项；原7/15语义保持；单端诊断后恢复CH5差分新段并撤销标定 |
| 3 | DAC码0…4095 | — | 门限非阻塞更新，保持DAC开启 |
| 4 | 周期2…65536 µs | 高电平≤周期且≤65535 µs | 仅配置PWM；错误配置不影响独立采样 |
| 5 | — | — | 实测供电/前端及PWM配置合格后显式发射；先取消暗场标定，不依赖CAN或暗场完成 |
| 6 | — | — | 发射关闭，PA6主动输出低 |
| 7 | 0离开PA8、1中心PA9 | 未来3…5000 tick | 预约50 µs台架脉冲，要求当前段采样粗检通过及脉冲资源合格，不要求CAN/暗场结果 |
| 8 | 0关、非零开 | — | 比较器启停，使能须等实测供电/前端与DAC建立；DAC常开 |
| 9 | — | — | 停采并撤销结果，不自动重启 |
| 10 | — | — | 从停止态重新探测时钟、开流、自检，提供RAW；不自动确认空管 |
| 11 | — | — | PB1指示200 ms |
| 12 | 11位标准帧ID | 4字节小端数据 | 显式CAN测试帧，DLC=4，未就绪返回拒绝 |
| 13 | 必须1：确认空管 | — | 发射关闭且供电/ADC可用时，验证并锁存`s_startup_config`，重新低速检查和暗场标定，来源2 |
| 14 | — | — | 取消启动模拟检查/暗场标定，在必要电气条件通过后转RAW；不跳过供电和ADC安全条件 |

停采、诊断、故障、段变化以及发射使能撤销旧结果的当前适用性。最近成功结果仍可由`StartupCal_GetResult()`读取作证据，但必须同时看`s_cal.valid`。普通诊断不额外增加ADC校准次数；正式供电确认和真实ADC故障恢复会增加。

## 本地验证和以后上板

先运行 `py -3 tools/check_adc_configuration.py`，发现.ioc/生成代码漏改就报告并停止依赖步骤，不添加覆盖配置。`py -3 tools/selftest_drivers.py`包含两种校准、维护恢复、差分极性和共模越界；实际代码使用窄寄存器/HAL替身，通过不表示电路已实测。构建及内存门见发布README。

以后具备板卡时再验证：

1. 冷启动、NRST、软件复位各20次，CAN断开仍进入DARK_READY；没有2秒ADC初始化空等。测VDDA、外部1.65 V、TIA和PA6启动波形，确认阈值。
2. PA15有20 MHz，PB3只在时钟探测/连续采样时输出100 kHz；ADC在DMA前的软件触发诊断属于正常流程。PA6/PA8/PA9未显式请求时低，DAC启用后持续开启。
3. 故意让参考缓升、PA0/PA1越界或共模不合格，确认30 s不提交标定，并在电气条件允许时进入RAW；短接差分应近2048，两个方向输入小差分验证极性。CH8不影响自动检查。4095恒值不是低噪声证据。
4. 运行中停外部时钟，应约2 ms失效当前段；恢复/诊断后新段不复用旧预约或旧标定。正常连续采样不插入自动通道诊断。
5. 比较DMA输出脉宽、双通道和回绕边界；验证PWM成组更新、发射使能不会因暗场失效被反向关闭。
6. 检查CAN同步迟到、无ACK发送超时、Bus-Off，记录通信快照；不将这些失败当作ADC失败。

PA6生成配置已有内下拉，关闭态本版增加主动输出低。复位保持期软件无法控制：若EN/DIM浮动，硬件补10 kΩ下拉。

## DMA计数判读保持不变

`s_adc.dma_pending`是半满/全满回调累计数，不是待处理数或丢样数；100 kS/s、8192点环的总频率约24.414次/秒。4x过采样每组只向DMA发布一个平均结果，吞吐200,000字节/秒。`snapshot_busy/read_retries`可增长；真正丢样结合`read_dropped/read_overwritten`和硬件错误判断。[ADC drop调查](ADC_Drop_Investigation_20261228.md)

长运行至少90秒检查原始drop修复，再覆盖级联32位约11.93小时回绕。主机Watch读取不是原子快照，即时生产/消费差只看趋势。暂停内核会制造缺口，不能据此把旧段当连续有效数据。
