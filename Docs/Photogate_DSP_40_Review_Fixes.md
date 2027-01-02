# 单光门DSP审查修复：0.7.3-gate-shadow

本轮按用户指定处理审查项1、2、3、4、6、7、8。默认SHADOW、100 kS/s、CH5差分、
8192点DMA环、冻结模板及速度暂定资格保持原配置；不修改IOC、Core生成区或链接脚本。

## 修复对应关系

| 审查项 | 当前行为与验证 |
|---|---|
| 1：旧候选跨模式/会话输出 | 模式变化重新建立检测上下文，清FIR、窗差、峰和精算任务后重新预热。新epoch同样清旧候选；以切换时硬件触发数隔离此前已触发及在途组，跳过软件消费积压，不重放旧波形。同模式/同epoch请求保持幂等。ACTIVE退出到SHADOW还撤销预约、待发布事件并退休旧epoch。 |
| 2：溢出隐藏丢发 | 待合并峰或精算任务溢出不再继续当前会话。统一退出OFF，撤销预约并退休epoch，保留overflow历史；不猜测丢了几发，也不让后一发沿用连续编号。待预约输出队列满时采用相同策略。 |
| 3：缺口后旧GPIO仍输出 | 段/索引不连续，或本轮检测期间ADC overrun、DMA、clock、read-drop计数增加，均撤销当前检测与预约，退休epoch、保持OFF。ADC/发射本身由既有驱动和安全条件决定；检测不自动恢复。 |
| 4：BUSY导致永久漏预约 | 3项固定队列保存确认事件；每个主循环最多处理队首一次。仅mask=0的BOARD_BUSY重试，总尝试最多8次；提前量不足不补发。单路成功视为终局，不重复整对预约。CAN等待预约终局后再报告对应OUTPUT标志。 |
| 6：负数左移 | 模板插值的有符号Q16缩放改用64位乘法；移位检查编译真实检测内核并运行同一合成测试，采用trap模式，不需要libubsan运行库。 |
| 7：参数范围与单位 | 校验检测宽度、Q16速度域、delta、速度范围、ADC码、比例、形状阈值、越限长度和保留字段，错误包不能应用或保存。既有256 B ABI、冻结参数字节及Flash schema3不变。 |
| 8：比值提前饱和 | Q16比值先以64位执行缩放、符号归一化和舍入除法，再对最终商饱和。用真实事件的出/入过渡时长核验asymmetry_q16。 |

## 调试器与CAN调用顺序

1. 等待本次静态初始化READY；默认SHADOW，确认`s_gate.detector_ready=1`。
2. 命令20 `arg0=非零新epoch`，或CAN 0x35建立会话。此动作清旧候选并使detector_ready归零。
3. 再次等待detector_ready=1；至少需要64个有效滤波点，另有FIR建立和主循环服务时间。
4. 命令17 `arg0=2`，或CAN 0x34切ACTIVE。接受后再次清旧候选并预热；
   以`measurement_ready=1`确认正式检测就绪，不把命令受理当成已经预热完成。
5. 新增采样错误或资源溢出后，模式保持OFF。排除原因后使用不同epoch重新建立会话，
   显式启动SHADOW/ACTIVE；不能复用已退休epoch。从OFF恢复可先建立新epoch，再命令17 arg0=2启用并等待measurement_ready；若需SHADOW观察，先启用SHADOW再按步骤1…4执行。CAN对BUSY/NOT_READY的后续新请求使用新请求序号。

从OFF显式启用也会重新预热。发射与ADC不会因为单纯OFF而停止；电源、ADC硬件故障仍走既有安全处理。
已经上总线的片段无法撤回，旧epoch退休及接收端重组超时继续适用。

新增观测字段：

| CAN 0x36字段号 | RAM字段 | 含义 |
|---|---|---|
| 0x046 | s_gate.last_fault | 历史最近退出原因：0无、1资格丧失、2采样错误/缺口、3队列溢出；成功重启不擦除历史。 |
| 0x057 | s_gate.pulse_busy_retries | BUSY后留待下一圈重试的累计次数；非失败事件数。 |
| 0x058 | s_gate.pending_outputs | 等待预约终局的确认事件数，0…3。 |
| 0x059 | s_gate.outputs_aborted | OFF、模式退出、维护或故障取消的待预约事件数。 |

`pulses_scheduled`按成功通道累计；`pulses_failed`按终局存在失败通道的事件累计，
BUSY等待阶段不先计失败。已有`peak_overflow/task_overflow/fault_leaves`及ADC错误计数继续保留。

## 参数硬边界

这些是当前整数内核及历史预算的输入约束，不是新的物理精度指标。

| 字段 | 当前校验 |
|---|---|
| min/max_width_points | 17 ≤ min ≤ max ≤ 1800。 |
| width_min/max_q16 | 使用样本Q16单位；min不低于检测min、max不高于检测max，且max > min。 |
| delta_q16_samples | 非负，严格小于有效速度域的最小宽度。运行时仍保留delta≥w拒绝分支。 |
| speed_min/max_mm_s | 1000 ≤ min < max ≤ 40000。 |
| 门限、名义门限、跳变 | ADC码1…4095；救援跳变不高于普通跳变。 |
| min/max_pair_gap | min > 0、max > min、max ≤ 1800。 |
| guard/fill/drop比例 | 相应Q8分数不超过256；启用guard时比例非零，放宽fill不高于普通fill。 |
| shape_max/rescue_rms_q8 | 1…256，救援不高于普通阈值；宽度放宽位置不超过最大检测宽度。 |
| max_exceed_points | 2…256，不能通过0关闭连续越限上限。 |
| reserved16/32 | 当前schema必须为0。 |

## 验证证据及边界

- `tools/selftest_drivers.py`完整回归107条PASS，包含既有启动、驱动、CAN、标定、双份Flash掉电测试；
  新增epoch/mode边界、60 ms软件积压隔离、快照BUSY不退休旧会话、缺口/read-drop、两种溢出、BUSY恢复/耗尽/过期、单路成功和取消等14个应用场景。
- GateProfile测试增加24个CRC正确但参数非法的拒绝案例及有效边界；检测结果核验实际Q16不对称比值；
  真实内核通过`-fsanitize=shift -fsanitize-undefined-trap-on-error`检查。
- 对研究分支64条实测录波离线回放，敏感/名义模式各62/62匹配、62/62形状通过，
  56/56有效录波恰好一次；有效标签中54确认/2疑似，未知标签中5确认/1疑似。
  1/7/64点切片一致，名义模式最大宽度误差0.000014样本，失败0。
- ARM完整构建零警告；Flash末址0x08014190 < 0x0801C000，DMA环0x20000250+16384；
  SRAM1预留末址0x200088F8，余14088 B。text=81722、data=592、bss=34472 B。
- 本次未烧板；新版本100 kS/s最坏负载、GPIO实际时序、重启及CAN压力需要台架验证。

**按用户选择，本轮未修复审查项5**：不切段连续运行约11.93小时后，32位y_since_reset回绕仍可能使窗和短暂失真。
不得把本轮回归通过写成已消除该问题或已完成长时间实板验收。
