# 硬复位0x20000：CAN启动路径调查

**历史记录：** 当前0.2.0已移除临时旁路及寄存器镜像/大故障快照；本文保留当时调查证据，旧探针字段和构建选项不代表现行接口。当前流程为暗场后自动100%发射并完成有光静态标定，见[完整时序](Startup_Sequence_Audit.md)和[联调说明](Driver_Bringup.md)。

版本说明：本文保留0.1.3调查和验证记录。当前0.1.5按新计划取消CAN对本地ADC/暗场标定的门控，CAN允许离线；0.1.4的串行门已被替代。后续`0.1.4-startup-order`按用户新的统一时序要求，改为等CAN及其它必要外设就绪后才启动ADC校准/自检；下文“ADC独立启动”仅描述0.1.3。当前启动规则与复测版本见[初始化时序检查](Startup_Sequence_Audit.md)。CAN异步同步、失败证据和bit17含义继续有效。

## 已确认的代码事实

用户报告硬复位/冷启动状态灯闪烁、应用错误`0x20000`，调试器烧写后软复位正常，且已排除调试器原因。旧版`s_can`全为0。

- 若该值来自`s_app.faults`，它是bit17，表示`CanRaw_Init()`失败，并非ADC采样率自检；ADC速率自检失败为bit20，即`0x100000`。
- 若该值来自`hcan1.ErrorCode`，HAL中同值是`HAL_CAN_ERROR_TIMEOUT`。同一数值在两个字段含义不同。
- 旧`CanRaw_Init()`把过滤器配置、`HAL_CAN_Start()`、通知启用三步合成一个返回值，没有保存失败步骤。`s_can.errors/last_error`只由运行时IRQ回调更新，通知在启动成功后才启用，初始化失败时这组观测量可以全部为0。
- 本仓库HAL_CAN_Start在清除INRQ后忙等INAK清零，超过10 ms将HAL状态改ERROR并返回失败。外设初始化早在`MX_CAN1_Init()`完成；若该函数失败会进Error_Handler，而不是应用bit17。
- 应用把CAN初始化失败永久复制到`initialization_faults`，后续即使硬件同步完成，也不再尝试提交HAL监听态或启用通知，所以恢复条件具备后仍闪灯。

## 与冷启动的关系和证据边界

RM0394规定：bxCAN退出初始化需要在CANRX上观察到连续11个隐性位，并以INAK清零确认；在1 Mbit/s下11位名义为11 µs，但RX电平/总线未满足条件时不能仅按这个时间推断何时完成。[ST RM0394 §45.4、§45.9](https://www.st.com/resource/en/reference_manual/rm0394-stm32l41xxx42xxx43xxx44xxx45xxx46xxx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf#page=1502)

硬件文档标明TJA1044GTK/3Z的VCC为5V、VIO为3.3V、STB固定低，PA11接RXD。NXP说明收发器有欠压监控，正常模式取决于供电与模式条件。[NXP TJA1044数据手册](https://www.nxp.com/docs/en/data-sheet/TJA1044.pdf)

因此冷启动时供电、RXD或总线条件晚于MCU就绪、而稍后软复位条件已稳定，是与现象相容的假设；目前没有冷启动失败的INAK/RXD或电源波形，不能确认具体物理根因，也不能仅凭`s_can`全0排除启动失败。未检测到主机ACK不妨碍空闲总线同步，不应要求主机先发报文或用ACK解释此阶段失败。

## 0.1.3修复

- `CanRaw_Init()`同步完成过滤器配置、请求退出初始化后立即返回。返回成功表示受理；`CanRaw_IsReady()`才表示可收发。
- 主循环Service检查INAK与SLAK，均清零后提交HAL监听态并启用通知；没有延时、轮询等待或不断重启CAN控制器。
- 使用1秒诊断宽限期；超时仅记录一次故障，仍观察未完成的硬件同步。条件迟到恢复后自动就绪，应用当前bit17清零，历史故障与失败快照保留。持续RX低/总线错误不会被宣告成功。
- CAN等待或失败均不阻塞ADC启动/消费；无主动报文，测试发送仍需显式命令。
- `s_app.reset_csr`在App初始化锁存RCC_CSR后清复位标记，用于区分NRST、掉电/BOR和软件复位；标记不一定互斥。
- 无`.ioc`更改，不改CAN位时序、引脚或收发器控制。

状态`startup_state`：0空闲、1等同步、2就绪、3失败。阶段`startup_stage/failure_stage`：1过滤器、2同步、3通知、4就绪。原因`startup_error`：0无、1HAL状态、2过滤器、3同步超时、4通知。

`startup_*`保存当前启动状态，`failure_*`保存最近一次失败快照，字段含HAL返回状态/错误码/句柄状态、MCR、MSR、ESR、PA11电平。同步超时由驱动诊断，不伪造HAL错误码，因此`failure_hal_status=HAL_TIMEOUT(3)`而`failure_hal_error=0`是合法组合。

## 软件验证与硬件复测

宿主测试编译真实CAN驱动，模拟过滤器/通知失败（包括HAL错误码仍为0）、总线同步超过25 ms、同步1秒超时、持续未就绪、1秒后迟到恢复，验证无HAL_CAN_Start调用、未就绪禁止收发、失败快照恢复后不丢失。应用测试另验证CAN失败时ADC仍启动、超时后bit17出现、迟到恢复清当前bit17但保留历史，以及复位原因锁存。原采样、脉冲、DAC/PWM和CAN队列测试继续运行。

新固件未烧写。用户复测时确认版本`0.1.3-can-startup`，保留Ozone的`s_can`、`s_app`整结构Watch：

| 失败观测 | 指向的检查 |
|---|---|
| `failure_stage=2`，`failure_msr & 1 != 0` | 确认等待退出初始化/总线同步 |
| 同时`failure_rx_high=0` | PA11采样时为低；核对收发器VCC/VIO/STB、RXD及总线启动波形，单次低不能证明持续显性 |
| 同步超时但`failure_rx_high=1` | 单次高不能证明11位序列有效；核对CAN位时序、干扰及RX实际波形 |
| `failure_stage=1` | 过滤器或HAL初始状态路径，检查HAL状态/错误，不归因于总线同步 |
| `failure_stage=3` | 通知启用失败，检查句柄状态和错误 |
| `startup_state=2`、当前faults=0 | 已恢复；历史bit17非0表示启动曾超时，检查`startup_elapsed_ms` |

断电冷启动/NRST各至少20次，并与软件复位对比。只有寄存器快照和引脚波形吻合，才确认电源/收发器的物理建立时序原因；不通过任意增加全局延时掩盖持续故障。
