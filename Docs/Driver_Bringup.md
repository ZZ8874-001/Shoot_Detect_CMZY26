# 驱动、静态初始化与双向时间常数标定联调

当前固件`0.5.1-local-decay`。用户已验证PA6、对管及模拟前端；本版恢复完整检查，**暗场完成后自动100%点亮，有光静态标定成功后保持点亮**。本机无板卡/调试器，本版未烧写。

[完整时序](Startup_Sequence_Audit.md) · [初始化PNG](Images/Initialization_Timing.png) · [SVG](Images/Initialization_Timing.svg) · [固件发布](../release/local-decay-v0.5.1/README.md)

[单发波形录制系统实施计划](Waveform_Recording_Plan.md)已在`0.6.0-waveform-recording`实现：固件共享结构`s_recorder`（magic 0x31524357，ABI 1）与原始环`g_waveform_ring`，布局清单由`tools/recorder_layout.py`生成并放入`tools/waveform_recorder/firmware/<build-id>/recorder_layout.json`；上位机见`tools/waveform_recorder/README.md`。录制占用（非IDLE，含READY/ABORTED待释放）期间，调试邮箱中修改采样/光源/校准/Flash的命令返回BUSY；STOP/关光/真实硬件故障优先，先把未完成录制置ABORTED再执行原动作。真实探针与台架试验尚未验证。

当前流程与CAN/Flash精确约定见[校准控制与双份Flash](Calibration_Control_And_Flash.md)。开机只做暗/有光静态及自检，阶跃点亮到100%，随后ADC自动连续运行。初始化中不受理校准启动；τ仅命令15或CAN START触发，并自然接续同一ADC流。R²门限0.90。Flash仅显式SAVE停流保存，结束后完整静态重检和新段自检。

ADC仍是40MHz、CH5差分、12.5周期、4x右移2、100kS/s，DMA2_CH3循环8192半字，OPAMP Follower，DAC常开。差分零码2048，电压近似`(均值−2048)×VDDA_mV×1000/2048`，保留Q16均值精度。未接入检测/测速，measurement_ready=0。

## 必要观测

| 字段 | 语义/正常最终值 |
|---|---|
| `g_firmware_version` | `0.5.1-local-decay`，必须与加载ELF匹配 |
| `s_app.startup_stage` | 0供电、1 ADC、2测VDDA、3正式校准、4复核、5前端、6暗检查、7时钟、8开流、9采样自检、10暗统计、11暗完成过渡、12 RAW、13停止、14故障、15点亮准备、16有光检查、17有光统计、18 READY；19关光尾部、20暗场复核、21开光尾部、22有光复核；23/24废弃，25预检查、26固化停流、27写Flash，写后完整静态重检再进入18 |
| `s_app.calibration_phase` | 0暗场、1有光 |
| `s_app.hardware_ready/analog_ready/light_cal_valid` | 最终1/1/1 |
| `s_app.dark_cal_done/dark_cal_valid/measurement_ready` | 最终1/0/0；暗场完成但当前已开光，不声明检测算法就绪 |
| `s_app.ready_mask/pending_mask` | bit0供电、1 ADC、2前端、3时钟、4采样自检、5模拟检查、6暗场完成、7 DAC、8有光有效、9发射使能、10双向高通参数；无τ正常0x3FF/0，有效τ可为0x7FF/0 |
| `s_store.state/reason/active_slot/sequence/slot_a/slot_b` | 双区状态/选区/序号；存储和上电恢复规则见控制与Flash说明 |
| `s_app.stored_record_valid/stored_record_applied` | Flash记录已校验载入/本次条件匹配后已采用 |
| `s_hpcal.valid/fitted_mask/forward.tau_us/reverse.tau_us` | 整对有效=1、方向掩码=3；正/反向τ单位µs；`s_app.highpass_cal_valid`同步显示整对资格 |
| `s_adc.samples/segment/overruns/dma_errors/clock_errors/read_dropped/read_overwritten` | 正常段号2，计数持续增长；错误/丢样不新增 |
| `s_adc.last_mean_q16/last_diff_uv/last_min/max/last_rms` | 同一最近窗口，至少256点；Q16均值除65536，电压µV约2.56 ms更新；last_mean仅保留旧整数口径，电压直接从完整总和换算 |
| `s_adc.calibrations/calibrations_single/calibrations_differential/resets` | 正常4/2/2/0；暗→有光不重新ADCAL |
| `s_adc.fault_reason/fault_ms/fault_segment/failure_stage` | 保留简洁失败原因/时间/段/阶段，不再复制寄存器 |
| `s_app.diag_requested_mask/diag_valid_mask/diag_ms` | 最近诊断请求/有效通道/发布时间；未测通道值可能陈旧 |
| `s_app.diag_ch5/ch6/ch8/diag_vrefint/diag_diff5/diag_diff_uv` | PA0/PA1/可选PA3单端、VREFINT、差分CH5码/µV；CH8不自动读取 |
| `s_app.vdda_mv/reference_mv/common_mode_mv/common_mode_ok/analog_check_faults` | 最近低速供电/参考/共模及不满足项，不是运行中快速共模监控 |
| `s_app.local_faults/communication_faults/faults/fault_history` | 本地/通信/当前合并/历史；CAN错误不阻断本地流程 |
| `s_app.failure_stage/failure_phase/failure_reason` | 首次失败阶段/暗或有光/原因，当前状态另看startup_stage |
| `s_power.minimum_ready/qualified/vdda_mv/generation/timeouts/losses/config_valid` | 最低门和实测供电资格分开；内部仍实时核验PVD/PVM配置与标志 |
| `s_clock.probe_state/consecutive/probe_ticks/probe_ms/timeouts` | 必须两个10 ms窗口各约1000 tick；这是必要时钟自检，不是临时寄存器探针 |
| `s_cal.phase/status/reason/valid/windows/accepted_points/baseline_q16/rms_q8` | 当前阶段标定；基线除65536、RMS除256为ADC码 |
| `s_emitter.enabled/period_us/high_us` | 最终1/1000/1000；正常启动前半段保持关闭 |
| `s_board` / `s_can` | 保留复位/启动阶段及失败原因、通信计数；临时寄存器转储已删除 |

`analog_check_faults`：0x01参考偏差，0x02单端护栏，0x04差分护栏，0x08共模，0x10五帧稳定条件未满足。`faults`：bit16 DAC/模拟输出、17通信、18 ADC启动、19 ADC流、20采样粗检、21供电超时、22标定任务超时/无效、23外部时钟超时、24发射配置/保持故障、25显式双向任务失败(0x02000000)、26固化失败(0x04000000)。单纯高通拟合失败仍尝试恢复100%发射及有光基线，保留原始采样。bit0…8仍是板级配置位。

`ADC fault_reason`：0无、1硬件阶段、2IRQ、3快照忙且无进展、4轮询超期、5DMA剩余越界、6触发/DMA进度不一致、7DMA无进展、8样本越界、9最低供电失效。临时大快照删除后，详细外设值由Ozone外设窗口直接读。

## 控制邮箱

先写`s_app.arg0/arg1`，最后写`command`，继续运行主循环。`command_result`：0受理、1忙、2参数错误、3未就绪、4过期、5队满、6冲突、7失败。不要只改`s_emitter`观测字段，也不从调试器调用业务函数。

| command | 参数 | 行为 |
|---:|---|---|
| 1 | 无 | ADC故障或采样粗检失败后恢复；恢复到必要RAW资格，不默认空管或自动点亮 |
| 2 | arg0掩码：单端CH5=1、CH6=2、CH8=4、VREFINT=8、差分CH5=16 | 普通维护诊断，关闭发射、切段、撤销标定，之后恢复RAW；27不含CH8，31全项 |
| 3 | arg0=0…4095 | 非阻塞更新DAC门限，DAC保持开启 |
| 4 | arg0周期µs，arg1高电平µs | 配置PWM；发射中修改会撤销有光标定并转RAW，按显式参数继续输出 |
| 5 | 无 | 显式开启已配置发射，取消自动任务/旧标定，转RAW |
| 6 | 无 | 关闭发射；不会被正在退出的有光初始化自动重新开启 |
| 7 | arg0=0离开/1中心，arg1=未来3…5000 tick | 预约50 µs脉冲；按自身硬件条件放行 |
| 8 | arg0=0关/非零开 | COMP2启停，须供电、前端和DAC建立合格 |
| 9/10 | 无 | 停采/从停止态重新开流及自检；RAW，不自动点亮或标定 |
| 11/12 | 事件确认；CAN测试ID/数据 | 保留原台架入口 |
| 13 | arg0=1确认空管；先用命令6关闭发射 | 重跑完整暗场→阶跃100%点亮→有光静态，不自动测τ；锁存配置并递增代次 |
| 14 | 无 | 取消当前检查/标定，有光阶段关闭发射；必要条件满足后转RAW |

命令15：`arg0=1`确认空管，在初始化结束的合格READY/100%发射RAW中测双向τ，先复核有光背景，取`s_hpcal_config`快照；命令14取消。新增命令16：`arg0=1`确认空管维护并允许停流，保存当前有效整对τ，随后完整静态重检恢复。CAN START/CANCEL/READ/SAVE见控制与Flash说明。结果读取、错误码和台架步骤见[双向标定](Highpass_Calibration.md)。

读取暗场/有光结果分别用`StartupCal_GetResultForPhase(STARTUP_CAL_DARK/LIGHT, &result)`；保留的历史值不能绕过当前`valid`和上下文。PB0在最终有光有效时常亮，本地故障快闪，其余慢闪；CAN离线不单独触发本地快闪。

## 验证与发布

先运行`py -3 tools/check_adc_configuration.py`，发现生成漏改就报告并停止依赖步骤；没有USER CODE配置覆盖。运行`py -3 tools/selftest_drivers.py`验证启动、两种校准、稳定性、自检和两阶段故障恢复，再交叉编译和检查布局。旁路宏/旧make参数已移除，使用会报错。

发布HEX放版本目录，BIN/ELF在`artifacts/`，`.build/`全部Git忽略。Ozone需加载本版ELF，旧探针字段已不存在；原CSV/调试配置和旧release保留。本版新增两阶段标定尚需上板冷启动、NRST及软复位、断CAN、遮挡/饱和、取消和掉电恢复验证。
