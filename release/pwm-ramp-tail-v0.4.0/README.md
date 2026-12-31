# 0.4.0-pwm-ramp-tail

按用户选择，改用PWM平均光强斜坡尝试减小大阶跃扰动，并在输出恒定后的恢复尾部识别正反向τ。最初统一1秒的试验建议已撤回：参考TI调光资料，结合本板候选τ/幅度/噪声预算，默认改为**开光300ms、关光150ms、载波1kHz**。推导、来源和适用限制见[PWM斜坡标定说明](../../Docs/PWM_Ramp_Calibration.md)。这些是有依据的台架初值，尚非验证后的最优值。

本机无板卡/调试器，未烧写；不写Flash，不实现DSP补偿/检测，不修改`.ioc`或生成代码。

## 文件与版本

- `Shoot_Detect_CMZY26.hex`：应用烧录镜像，起始地址0x08000000。
- `artifacts/Shoot_Detect_CMZY26.elf`：Ozone配套符号；`artifacts/Shoot_Detect_CMZY26.bin`：二进制镜像。
- `SHA256SUMS`：三种镜像及本说明校验；`SOURCE_SHA256SUMS`：关键源码、配置、测试、文档与图表快照。
- `.build/`全部Git忽略；MAP/O/D/LST、宿主测试日志及计算表不作为发布文件。

烧写后使用本版ELF并核对 `g_firmware_version="0.4.0-pwm-ramp-tail"`。模块结构新增字段，不能沿用旧绝对地址；原CSV/Ozone配置和旧release不改写。可用PowerShell `Get-FileHash -Algorithm SHA256 <文件>`与清单核对。

## 已实现的行为

1. 初次自动点亮在阶段15从0%缓升300ms到100%，末值生效后继续原有有光低速检查及静态标定。
2. 有光静态通过后进入23：100%→0%缓降150ms，保持ADC连续采样；末值稳定后GPIO低接管，进入19记录30s关光尾部并拟合，再在20复核暗场稳定。
3. 阶段24：0%→100%缓升300ms；末值稳定后进入21记录30s开光尾部并拟合，再在22复核有光稳定。
4. 最终18 READY保持100%发射；只有两方向模型通过且工况匹配才发布高通参数。`measurement_ready`仍0。两方向尾部采集合计60s，稳定复核通常约2s，斜坡合计450ms，另加拟合和调度时间。

TIM16由主循环非阻塞更新预装载值，不加DMA/IRQ，不在运行中发UG或清CNT；末值等待至少一个载波周期+1ms生效。超过20ms未服务或输出保持失败时中止并关光。手动配置/开启发射取消自动调度并保留用户显式输出；停止、维护、取消和电气故障可直接关光。

斜坡期间也检查同一份经过最终有效性校验的ADC摘要，记录极值、点数及段连续性。斜坡内削顶/缺口不会被丢弃后伪造成有效τ；斜坡结束才建立尾部时间原点与拟合桶。估计器仍拟合`B+A_tail exp(−t/τ)`，不把斜坡段按阶跃模型解释，也不假定占空比已经对应线性实际光强。原质量门限、100kS/s CH5差分、16KiB DMA环、四次ADCAL、常开DAC和独立CAN策略保留。

## 参数与Watch

| 字段 | 值/含义 |
|---|---|
| `s_hpcal_config.ramp_on_ms/ramp_off_ms/pwm_period_us` | 300 / 150 / 1000；后续任务开始时取快照 |
| `s_app.startup_stage` | 双向阶段23→19→20→24→21→22→18 |
| `s_emitter.ramp_state` | 0空闲、1斜坡、2等末值、3完成、4取消、5故障 |
| `s_emitter.ramp_elapsed_ms/ramp_duration_ms/ramp_updates/ramp_max_gap_ms` | 实际进度、计划时长、写入次数及最大服务间隔 |
| `s_hpcal.status` | 新增6斜坡；原1尾部采集、2拟合、3完成、4失败、5取消保留 |
| `s_hpcal.ramp_elapsed_ms/ramp_samples` | 当前方向斜坡进度 |
| `s_hpcal.elapsed_ms/samples/bins/fit_evaluations` | 当前方向尾部采集及拟合进度；尾部开始时计时归零 |
| `s_hpcal.forward/reverse` | 完成/失败才保存，含τ/原因/质量及斜坡首末计数、实际时间、点数和配置快照 |
| `s_hpcal.valid/fitted_mask` | 整对通过后1/3；部分结果或最后方向完成不代表有效 |
| `s_emitter.enabled/period_us/high_us` | 最终1/1000/1000，PA6持续高 |

命令1…15编号保持。命令15、arg0=1在有光READY下确认空管后重测，14取消。`edge_before/edge_after`从本版开始表示**斜坡结束后的尾部采集起点区间**；斜坡本身另看`ramp_first/ramp_last`。`minimum/maximum`包含斜坡及尾部。原0.3.1完整均值电压换算修正保留，使用`last_mean_q16/65536`与`last_diff_uv`观察窗口均值。

## 时长依据摘要

TI给出的PWM范围和约100µs电流建立时间支持选择1kHz载波，但没有直接规定包络时长。一阶近似下，有限线性光强斜坡结束的幅度为`A×τ/T×(1−exp(−T/τ))`。用现有失败候选作数量级预算并留3ms末值/消隐衰减，1秒会使开/关尾部约74/34mV，低于当前约193/185mV幅度门；300/150ms约247/211mV。因此分方向选择试验初值，保留原信噪比门。

原候选R²未达标、实际PWM光强并非理想线性包络，故本预算不保证实际幅度或τ。PWM每周期仍开关满幅电流，瞬时共模/削顶和非线性必须实测。未通过模型时继续保留失败，禁止直接使用候选τ作DSP补偿。详见[资料与计算](../../Docs/PWM_Ramp_Calibration.md)、[本地预算图](../../Docs/Images/Ramp_Duration_Budget.png)及[时序图](../../Docs/Images/Initialization_Timing.png)。

## 验证

- 只读`.ioc`/生成配置检查通过：CH5差分、12.5周期、OPAMP Follower。
- 13个宿主可执行文件，81条PASS；包含新PWM单调斜坡、影子值建立、时基回绕、无运行中UG/CNT重置/DMA、迟到服务/输出丢失、初次点亮取消、双向斜坡取消/维护/手动接管、采样连续性、斜坡内削顶及原有估计器/驱动/启动回归。
- 17个App/Common源通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；独立目录完整构建零警告。
- text=55820、data=552、bss=27568字节；Flash加载末址0x0800DC38，低于保留区0x0801C000。
- 16KiB DMA环0x20000228；SRAM1计入链接预留后末址0x20006DD8，余21032字节。
- HpCal私有状态4400字节、观测528字节、配置44字节；PWM观测40字节、私有状态16字节。新函数ARM编译栈报告：RampStart/Service各24字节，应用RampService184字节，不含调用链。
- 本地生成预算图、初始化图和合成尾部示意图并目视检查。所有示意数据均不是板端实测。

## 台架限制

本次软件模拟使用平均光强近似，不能验证LM3405真实启动、电流脉冲纹波、TIA过冲或ADC动态共模。需同步观测PA6、LED电流、PA0/PA1及TIA，比较多光强下的尾部幅度、τ/R²/残差与斜率依赖。修改斜坡时长不能代替模拟输入调理；即使平均包络变小，瞬时共模仍可能越界。台架验收步骤见[PWM说明](../../Docs/PWM_Ramp_Calibration.md)。

HEX SHA256：`6cb3741084e0a77cc0dcd5efa3bcb5ceac8e1591ae06fb317dca2aa054e79630`
