# 0.5.0-manual-step-store

开机保留暗场、有光静态标定，阶跃点亮至100%，完成后自动连续ADC待命；双向时间常数仅由调试器或CAN显式触发。初始化期间拒绝校准启动、重标定和SAVE，不延迟排队。显式SAVE可暂停采样，将完整有效参数写入A/B双份Flash，再完整检查和重建数据流。

本机未连接板卡或调试器，未烧写。主控调用待后续接入，本版只实现检测板CAN入口、回复及协议。

## 文件与辨认

| 文件 | 用途 |
|---|---|
| [Shoot_Detect_CMZY26.hex](Shoot_Detect_CMZY26.hex) | 应用镜像，起始0x08000000，不包含Flash校准区初始内容 |
| [artifacts/Shoot_Detect_CMZY26.elf](artifacts/Shoot_Detect_CMZY26.elf) | 本版Ozone配套符号 |
| [artifacts/Shoot_Detect_CMZY26.bin](artifacts/Shoot_Detect_CMZY26.bin) | 二进制镜像，基址0x08000000 |
| [SHA256SUMS](SHA256SUMS) | 三种镜像和本说明的SHA256 |
| [SOURCE_SHA256SUMS](SOURCE_SHA256SUMS) | 关键源码、配置、测试、文档和图表的发布快照校验，路径相对仓库根 |

烧写后核对`g_firmware_version="0.5.0-manual-step-store"`，加载本版ELF；新增结构成员后不能沿用旧绝对地址。MAP/O/D/LST及其它构建中间文件仅保留在Git忽略的`.build/`。使用PowerShell `Get-FileHash -Algorithm SHA256 <文件>`核对发布清单。原有release镜像、CSV、Ozone配置和根build不覆盖。

## 行为与调试

开机流程为电源/ADC内核→VREFINT供电实测及正式单端/差分校准→前端/低速检查→暗场连续采样自检及静态统计→停流切段、阶跃100%点亮→有光检查、新段自检及静态统计→READY。正常启动仍四次ADCAL；DAC常开，CAN可离线。双向τ未执行不阻挡READY，也不计入pending；无历史τ时正常`ready_mask=0x3FF/pending_mask=0`。`measurement_ready`仍0，检测、测速和DSP补偿尚未实现。

先写`s_app.arg0`，最后写`s_app.command`：

| 命令 | 参数及用途 |
|---:|---|
| 13 | arg0=1，确认空管；先用命令6关光后，重新执行完整暗场/有光静态初始化 |
| 14 | 取消；SAVE取消后保持关光、停采，可命令10显式恢复RAW，或13重新静态初始化 |
| 15 | arg0=1，确认空管，显式测正反τ；允许合格READY或100%发射RAW |
| 16 | arg0=1，确认空管维护及允许停流，固化当前完整有效整对τ；完成后自动完整重检 |

命令1…12编号保留。受理`command_result=0`不代表任务完成。初始化中13返回BUSY；15/16不受理。普通静态标定不附带τ。

显式τ流程：有光稳态复核→关光阶跃/反向30s→暗场稳态→开光阶跃/正向30s→有光稳态→原READY/RAW。全程接续同一ADC段、通道、100kS/s和DMA，不额外ADCAL、不停止计数。仅复用最终校验成功的统计摘要及320个有界时间桶，不保存60秒完整波形。每次稳态复核独立30s预算，方向拟合最长5s软件预算；不会阻塞主循环等待60s。

PWM斜坡专用状态、接口和参数已移除；普通PWM配置保留。R²阈值集中改为0.90，其余幅度/噪声、残差、范围、削顶、连续性及稳定性门保留。正反τ不要求对称，不使用失败候选；显式失败仍bit25及原故障灯，未请求不报此错误。正常任务结束恢复100%发射；电气错误或取消按安全条件退出。

观察`s_app.calibration_active/calibration_job_ms`与`s_hpcal.status/reason`判断进度；结果查看`s_hpcal.forward/reverse.tau_us/r2_ppm/fit_rms_q8`。整对采用要求`s_hpcal.valid=1`、`fitted_mask=3`及任务编号匹配。`s_adc.last_mean_q16/last_diff_uv`保留完整窗口均值精度修正。

CAN标准数据帧0x520、DLC8、版本2：0x30开始、0x31取消、0x32查询、0x33保存；回复0x521。包含8项请求去重、冲突检查、有界回复队列，原0x20时间戳探测及0x523…527事件格式保留。精确字节、返回值与查询对象见[控制与Flash协议](../../Docs/Calibration_Control_And_Flash.md)。

## 双份Flash与严格停启

| 分区 | 页号 | 地址半开区间 |
|---|---|---|
| 应用112KiB | 0…55 | 0x08000000…0x0801C000 |
| 设置预留4KiB，本版不写 | 56…57 | 0x0801C000…0x0801D000 |
| 校准A，6KiB | 58…60 | 0x0801D000…0x0801E800 |
| 校准B，6KiB | 61…63 | 0x0801E800…0x08020000 |

每区独立64字节头、688字节负载。STARTED=`0x5354415254414231`，COMMITTED=`0x434F4D4D49544142`分别占独立64位编程字，配序号、头CRC、负载CRC和语义校验。只擦非活动区，先写数据并完整回读，最后写提交字；新提交后旧副本继续保留。下次复用完整重擦，不凭全FF跳过擦除。启动只读扫描，拒绝未提交/损坏/不兼容记录并回退，不自动格式化。若当前参数已从有效Flash载入，重复SAVE直接确认DONE，不停流、不重复擦写、不增加saves计数。

固化前确认触发/ADC/DMA停止、输出关闭、软件及通信边界清理、电源合格。L432为单硬件Bank，擦写会阻塞同Bank取指，所以明确在停采后执行；每次主循环维护最多单页擦除或一个双字编程。

完成后重新供电资格确认、正式单端/差分ADCAL、前端/低速检查、时钟检查、DMA清环/逐点回读、硬件装载回读、自检及暗/有光统计，不直接跳回READY。正常SAVE恢复增加两个采样段、两次ADCAL；旧缓存、游标和通信事件不拼接进新流，历史错误计数不清零。失败/取消保留旧Flash副本并撤销当前适用状态；固化故障另有bit26。

上电加载历史τ，仍实测本次暗/有光背景。采样配置、VDDA差≤10mV、参考差≤5mV且本次静态合格后才采用；看`s_app.stored_record_valid/stored_record_applied`和`s_hpcal.loaded_from_flash`区分载入与当前有效。新测量失败不会自动冒用旧结果。实际校准区ECC读取走受限NMI转发，不在ISR写Flash；其它NMI安全停机。

升级应仅擦应用占用页；烧录器整片擦除会清掉A/B两区。独立标志和双CRC不能抵御两区同时物理损坏或超规格供电，不能代替BOR/电源设计及实板掉电验证。

## 本地验证

- 配置检查通过：CH5差分、12.5周期，OPAMP保留Follower；本轮未修改IOC。
- 15个宿主可执行文件、81条PASS，覆盖初始化命令门控、READY/RAW接流、阶跃质量/取消/硬件故障、保存停流与重建、历史加载及旧背景重测。
- 存储测试包含970个A→B/B→A擦除、编程、提交阶段模拟掉电用例，另测CRC、读取失败/ECC回退、语义不兼容、序号冲突、电源和取消。
- 检测板公共时间戳/报告器另6条PASS。整套`tools/test_shot_timing.py`的主控部分因缺少`ODW_Gimbal/Application/shot_host.c/.h`不能执行，本版未修改嵌套主控工程。
- 21个App/Common源通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；独立目录完整构建无警告。
- text=62712、data=584、bss=30288字节；Flash加载末址0x0800F740，低于保留区0x0801C000。
- DMA环0x20000248、16384字节；SRAM1计入链接预留后末址0x20007898，余18280字节。
- 初始化SVG/PNG由本地Python/Pillow生成并检查：[时序简图](../../Docs/Images/Initialization_Timing.png)、[可缩放SVG](../../Docs/Images/Initialization_Timing.svg)。

在供电/时钟及时稳定且背景立即合格的假设下，普通静态启动约3～5s是数据窗与检查预算估算，实际读取`s_app.startup_elapsed_ms`；每个静态阶段可能等待到30s。不再包含约60s双向τ采集。SAVE恢复也需要重新静态检查，不能将Flash写完等同于采样恢复。

本地模拟不代替板端时序、最坏执行时间、真实ECCD NMI与随机断电实验。台架应验证冷上电/NRST/软件复位、CAN离线、PA6和触发波形、两区反复保存及各阶段掉电；大差分瞬态的共模范围和模型质量仍需同步PA0/PA1核验。详情见[双向标定说明](../../Docs/Highpass_Calibration.md)及[联调流程](../../Docs/Driver_Bringup.md)。
