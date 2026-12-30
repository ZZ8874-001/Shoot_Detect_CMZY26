# 初始化、自检与暗场基线标定：0.1.9

0.1.9在下列默认检查路径上增加可编译旁路：`APP_ANALOG_CHECK_BYPASS`默认0，设1后阶段6完成一帧有效诊断就继续时钟/DMA/20 ms自检并进入RAW，跳过五帧稳定等待和暗场任务；模拟未通过项保留、analog_ready及dark_cal_valid为0。供电/ADC/时钟/DMA条件保持，详见[宏旁路说明](Analog_Check_Bypass.md)。

默认检查路径以 `0.1.8-adc5-differential`为基础，主通道为PA0−PA1的CH5差分，OPAMP保持Follower，详见[差分对齐](ADC5_Differential_Alignment.md)，保留0.1.5的ADC/采样分离与暗场流程，进一步按本板VDDA经L9与VDD同源修正最低供电门，见[0x200000调查](Power_Gate_Investigation_20261230.md)。0.1.4统一等待和CAN串行门已被替代。本轮电脑未连接板卡或调试器；验证仅来自本地编译和寄存器模拟。实际上电波形、模拟稳定参数和最坏执行时间待台架验证。

![初始化时序简图](Images/Initialization_Timing.png)

[可缩放 SVG](Images/Initialization_Timing.svg)。简图由本地 `py -3 tools/draw_initialization_timing.py` 生成，同时输出 SVG/PNG；图不按时间比例绘制。

## 依赖和实现边界

用户确认的启动约定：开机空管，发射关闭，自动测量含环境光影响的背景基线和噪声；CAN 允许离线。先用软件触发低速检查，再一次性启动 CH5差分连续 DMA。暗场通过只表示当前工况下的背景统计有效，`measurement_ready` 本版始终为0；有光检测、测速、光学响应验证和 Flash 持久化不在本版实现中。

区分三个过程：ADC硬件初始化/校准取决于自身供电、内部稳压器与40 MHz转换时钟；外部20 MHz经TIM2产生采样触发，只影响连续采样；模拟和数字统计是否可信要依靠有效读数判断。CAN不是本地ADC的电气依赖。

硬件外部参考 R5/R6 各100 kΩ、C11=4.7 µF，其标称戴维南RC约235 ms；它是PA0接收链参考，**不是MCU的VDDA/VREF+**。MCU VDDA/VREF+由3.3VD经L9供给。该RC及慢速背景伺服只解释可能的建立过程，不再转换成ADC初始化前的统一空等。[硬件说明](Hardware_Description.md)

## 启动状态机

| s_app.startup_stage | 阶段和动作 | 放行条件 |
|---:|---|---|
| 0 POWER_WAIT | 本板PVD启用后留1 ms工程裕量，再观察连续2 ms合格；独立VDDA变体才增加PVM4 | 板级最低条件；不是已证明3.3 V稳定 |
| 1 ADC | 退出DEEPPWD、开启稳压器和必要booster；首次单端与差分两种校准；1 µs校准后保护、ADRDY | 不等待OPAMP、DAC、CAN或外部时钟；ADC单阶段10 ms超时 |
| 2 SUPPLY | 每次读32个有效VREFINT/CH0结果并平均；成功测量之间至少20 ms | VDDA在3.0–3.6 V内，读数连续至少100 ms极差≤10 mV |
| 3 FORMAL_CAL | 实测电源合格后再次执行单端和差分校准；正常启动ADCAL总计4次 | 不改变前端参考、不启动DMA |
| 4 SUPPLY_VERIFY | 再测VREFINT，与正式校准前供电比较 | 仍在电压范围且变化≤10 mV；否则重新稳定/校准 |
| 5 FRONTEND | OPAMP工厂修调启动并等100 µs；DAC预写2048后一次开启 | OPAMP建立；DAC独立记录建立，失败不阻止ADC排查 |
| 6 ANALOG | 低速读取单端CH5/CH6、VREFINT及CH5差分，不使用CH8；每组32点，组间至少100 ms | CH5≈VDDA/2±100 mV；最近5次参考电压均值极差≤5 mV；PA0/PA1与差分码全部有效点在32…4063；共模VDDA/2±180 mV |
| 7 CLOCK | 独立探测TIM2→TIM1/TIM15，不武装ADC触发 | 连续两个至少10 ms窗口符合100 kHz±10%；超时仍观察迟到就绪 |
| 8 STREAM | 恢复CH5差分单rank/12.5周期/4x右移2，先准备DMA再启动级联定时器 | 新采样段，丢弃首组；无额外UG触发 |
| 9 SELFTEST | 从实际运行计至少20 ms，检查消费样本速率和错误增量 | 100 kS/s±10%，段不变，无新增overrun/DMA/clock/read-drop |
| 10 DARK_CAL | 只处理通过最终有效性校验的切片摘要 | 10个连续稳定窗口，合计至少100,000点 |
| 11 DARK_READY | 发布RAM结果并冻结首次READY用时 | 电源/发射/采样段/配置代次仍符合；不设置有光测量就绪 |
| 12 RAW | 可采样、未标定或标定被撤销 | 提供原始采样排查，不伪造标定通过 |
| 13 STOPPED | 用户停止或显式标定前停止中 | 用户重新启动或按任务继续 |
| 14 FAULT | 本地必要配置/ADC或采样自检失败 | 保留原因，安全输出；显式恢复或真实电源恢复按相应路径继续 |

时序值集中在 `App/startup_config.c` 的默认参数函数及 `App/board.h` 的硬件常量。默认阈值是v1工程值，不代表已通过台架验收。`s_startup_config` 可在调试器中修改，命令13验证后取快照应用并增加配置代次；当前任务不跟随调试器的零散改写。

最早 `main` USER CODE先记录RCC_CSR、DBGMCU_IDCODE、FLASH_OPTR并驱动PA6/PA8/PA9低电平。HAL/TIM7负责内部时钟就绪及毫秒计时；MX负责寄存器和句柄配置。应用上下文、统计接收回调先建立，再启用应用调度。生成代码中HAL_ADC_Init首次启用稳压器的短建立等待仍属于MX配置阶段；运行期手写状态机不会用它承担建立忙等。

`Core/`变化限于USER CODE：加入MX阶段记录、早期安全GPIO及CAN专属可返回失败路径。HAL_CAN_Init失败仅在明确的CAN MX阶段记录证据、关闭通知并将TX保持隐性后返回；系统时钟/ADC等必要MX失败仍进入安全停机。每个错误都保留首次失败快照。

## 模拟测量与校准细节

- L432的PVM4门限约1.8 V，不能照HAL通用注释的2.2 V判断。本板VDDA经L9从VDD供给，`BOARD_VDDA_INDEPENDENT=0`时关闭PVM4，最低门仅看PVD；独立VDDA变体设为1时仍须PVD和PVM4通过。监测器开启后需建立并核验配置读回，默认清零旗标不能立即视为有效电源。
- 粗测时开启模拟开关booster并非阻塞等300 µs，覆盖VDDA低于2.4 V的要求；实测电源稳定后关闭booster，再正式校准。正常ADC稳压器建立保护100 µs，覆盖数据手册20 µs要求。
- VREFINT是本芯片内部CH0，使用工厂 `VREFINT_CAL` 在3,000 mV条件下的校准值：`VDDA_mV≈3000×CAL/测得码`。工厂值0、越界或无效读数不通过。
- 低速诊断统一247.5周期，在40 MHz下采样约6.19 µs；开启VREFINT后等20 µs，覆盖12 µs启动及4 µs最低采样时间要求。
- 每次切换通道，以及后续两组转换之间出现超过1 ms间隔，均丢弃下一个完整过采样组，再累计32个有效结果；不把一次诊断结果当作单个未经保护的读数。
- 普通诊断不再次ADCAL；单端诊断前解除CH5差分占用，再独立测CH6；结束恢复CH5差分。4x右移2保持。运行中维护停止触发、取消预约并关闭发射，诊断后重新验证时钟、建立新段并重新自检。
- 真正ADC故障恢复会单独复位ADC1，保持本DMA通道禁用，不复位DMA控制器或DAC；校准后重新测供电及前端。ADSTP、ADDIS、ADRDY和ADCAL等待均有明确超时。
- DAC保留缓冲关闭、内部连接、无触发配置，不增加无实际效果的DAC缓冲偏移自校准；DAC更新与比较器各自使用独立建立期限。

器件依据：[DS11451](Menuals/DS11451.pdf)、[RM0394](Menuals/RM0394.pdf)、[ES0318](Menuals/ES0318.pdf)。参考节点/PGA关系只记录，不以尚未实测的斜率硬判通过；中间码也不证明前级未削顶。

## 暗场统计和结果

新增 `App/detect/startup_cal.*` 是纯整数、无HAL依赖模块。ADC驱动每圈最多读取64点，在切片最终校验通过后调用已注册观察者，提供 `segment/first/count/sum/sum_sq/minimum/maximum` 摘要。应用将摘要交给标定模块；回调不启停外设。没有第二份波形缓存，也不再遍历一次DMA数据。

快照BUSY不发布摘要、不推进读游标；段变化撤销当前任务，序号缺口/重复或削顶清除当前连续窗口。稳定性检查采用最近10个完整窗口，失败时继续滚动等待；不能使用旧的不连续窗口拼成有效结果。

默认每窗至少10,000点，可调范围10,000–20,000；切片不拆分，实际每窗可比门限多至63点。10窗总计至少100,000点，默认约1秒。检查：

- 所有点处于32…4063。
- 窗口均值极差≤`max(4 LSB, ceil(6×最大窗口RMS/sqrt(最小窗口点数)))`。
- 窗口RMS极差≤`max(1 LSB, RMS中位数×25%)`。

噪声自适应裕量仅用于避免噪声造成反复重启，不提供统计置信保证；没有绝对噪声合格上限。较高但稳定的噪声可以形成标定结果，结果不等于已满足未来检测要求。

差分DMA保留偏移二进制0…4095、零差分约2048；单端诊断码保持原意义。结果上下文包含channel/differential/zero_code，配置变化不能复用旧结果。保存基线Q16、方差Q16（64位）、RMS Q8、极值、样本数、首序号、任务/结果代次、源段、配置/电源/ADC校准代次、采样频率/位宽/过采样/采样周期、供电和参考电压、空管来源及用时。结果只在主循环再次核验上下文后发布。方差使用64位商余数分开缩放，避免直接左移大分子溢出；低于1 LSB的噪声仍可保留。

接口：`StartupCal_Request/Cancel/GetStatus/GetResult`及`AddStats/Service`。`GetResult()`可返回最近一次成功结果，但是否仍可用于当前工况必须同时检查 `s_cal.valid`；撤销标定不擦除最近成功证据。此数据是后续DSP初始化入口，本版没有虚构尚未实现的检测滤波器。

开机任务使用“启动空管约定”来源1。维护、停止、故障或显式发射后撤销适用状态；不能再默认空管。用户命令13以来源2显式确认后重新标定。开机曾被用户维护诊断干预，也不会偷偷恢复空管自动标定。

## 超时、控制和观测

供电最低条件或实测供电未稳定超过2 s置bit21并累计超时，仍继续观察；时钟探测超过1 s置bit23并继续观察。两者恢复后清当前等待故障，历史保留。前端检查与暗场标定共用从首次FRONTEND起算的30 s任务预算，成功提交后停止这个任务期限；30 s不是结果有效期。

30 s超时后 `s_cal.status=FAILED/reason=TIMEOUT`，bit22保留，若供电和硬件条件允许则继续或启动CH5差分原始采样；不再自动重试空管标定。命令13开启新任务后清当前标定失败位，历史仍在。ADC硬件阶段超时进入故障，显式命令1恢复，不通过无限重复校准掩盖问题。

`hardware_ready`、`analog_ready`、`dark_cal_valid`、`measurement_ready`分开；CAN另有`communication_ready/communication_faults`，不加入本地READY门。`s_app.faults`保留所有模块错误，PB0只看local_faults；因此CAN离线时faults可以含bit17，但暗场通过仍可常亮。

主要观测：

| 字段 | 说明 |
|---|---|
| `s_board` | 最早复位/修订/BOR配置，MX阶段、完成/失败掩码及首次失败快照；阶段枚举见board.h |
| `s_power.minimum_ready/qualified/vdda_mv/generation/timeouts/losses/sr2` | 最低门与实测资格分开；当前原始PWR状态；电源失效代次 |
| `s_power.cr2/status_gate_mask/blocking_flags/config_valid/vdda_independent/pvm4_enabled` | 配置读回/门控掩码/阻止位/配置有效/编译拓扑/PVM4使能；默认掩码0x0800；独立模式0x8800 |
| `s_clock.probe_state/consecutive/probe_ticks/probe_ms/timeouts` | 0初始、1探测、2合格、3超时仍观察；两个连续窗口 |
| `s_adc.core_ready/calibrations/calibration_factor/resets` | ADC内核就绪、实际硬件校准次数、校准因子及独立复位次数 |
| `s_adc.startup_stage/failure_stage` | 0初始、1前端预留、2时钟、3校准、4使能、5 DMA、6运行、7稳压器、8诊断、9恢复配置 |
| `s_adc.diagnostic_groups/diagnostic_discarded` | 低速转换组数及保护丢弃数，与连续DMA丢样无关 |
| `s_app.hardware_ready/analog_ready/dark_cal_valid/measurement_ready` | 本地采样资格、模拟检查、标定适用、有光测量资格；最后一项恒0 |
| `s_app.vdda_mv/reference_mv/diag_ch5/ch6/ch8/diag_vrefint` | 最近真实供电和通道读数 |
| `s_app.ready_mask/pending_mask` | bit0实测供电、1 ADC内核、2前端、3时钟、4采样自检、5模拟检查、6暗场有效、7 DAC建立 |
| `s_app.local_faults/communication_faults/faults/fault_history` | 本地、通信、合并当前及历史；按能力分别门控 |
| `s_app.failure_stage/failure_reason` | 首次应用级失败证据，阶段与原因分开；当前状态另看startup_stage |
| `s_cal` | 状态、原因、有效位、窗口数、已接受点数、重置次数、基线/RMS、最近成功代次 |
| `s_startup_config` | 待应用配置；命令13验证并锁存，非法值不应用 |

`s_cal.status`：0空闲、1累计、2候选待复核、3有效、4失败、5取消。reason：0无、1削顶、2序号缺口/重复、3漂移、4噪声变化、5工况变化、6超时、7取消、8无效输入。累计过程暂时的reason不等于任务已经FAILED。

## 软件验证与硬件验收边界

`py -3 tools/selftest_drivers.py`使用真实逻辑、ADC、时间、CAN、模拟输出、电源监测、应用编排及标定模块，以窄HAL/寄存器替身驱动；另编译真实board_boot验证只有CAN MX失败可返回。含旁路版共10个测试可执行文件、48条PASS；默认回归包含差分校准超时、正负极性、单端/差分维护切换、上下共模越界和CH8不参与自动流程，以及两种供电拓扑和CSV原始0x8100状态。覆盖电源/时钟迟到、供电缓升、非法VREFINT校准值、CAN各阶段失败、可选模块配置故障、ADCAL/ADRDY/停止超时、转换间隔丢弃、快照BUSY/覆盖、32位回绕、低于1 LSB噪声、较高稳定噪声、漂移/阶跃/削顶、取消/代次变化、维护恢复及超过30 s的成功结果保留。

本地构建独立写入 `release/analog-bypass-20261231`，检查Flash/SRAM/DMA布局。`.ioc`、用户Ozone配置、旧release、CSV与根build未覆盖。没有连接、烧写或调用调试器。

上板后再做：断电冷启动/NRST/软件复位各20次，CAN断开仍完成暗场；同步量VDDA、VREF_1V65、TIA、PA6和时钟；验证默认阈值及启动稳定过程。运行中停钟应约2 ms使当前段失效，恢复不得使用旧段结果。基线和噪声只对应发射关闭的当前环境。

PA6软件关闭态主动输出低，切换AF前先装好TIM16；PA8/PA9等比较输出准备好后才切AF。原理图未见EN/DIM外部下拉，软件不能覆盖复位保持期；若台架观察到浮动，硬件侧补10 kΩ下拉。本版未宣称数字GPIO能替代该复位期硬件约束。

0.1.7补充只读OPAMP配置、诊断有效性与首个ADC故障现场，不改变上述初始化控制流程。PA0/PA1短接试验和同相PGA/差模增益的区别见[专项调查](OPAMP_Input_Routing_Investigation.md)。
