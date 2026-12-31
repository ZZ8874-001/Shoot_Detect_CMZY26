# 0.2.0-startup-static

正常启动现在先完成暗场标定，再自动以100%占空比开启红外发射，完成有光静态输入检查、采样自检及基线/噪声标定，进入READY后保持点亮。用户已确认PA6、对管及模拟前端；本版仅本地编译和模拟测试，未连接或烧写板卡。

## 发布文件

- `Shoot_Detect_CMZY26.hex`：烧录镜像。
- `artifacts/Shoot_Detect_CMZY26.bin`：从0x08000000开始的二进制镜像。
- `artifacts/Shoot_Detect_CMZY26.elf`：匹配本版调试符号。原调试配置及CSV保留，但旧临时探针字段已经移除，不能用旧ELF解释新结构体。
- `SHA256SUMS`：本README和三种镜像的SHA256；`SOURCE_SHA256SUMS`记录关键源码、生成配置及测试脚本快照。
- `.build/`：MAP/O/D/LST等本地构建文件，全部Git忽略。旧release和根build不覆盖。

## 完整初始化

安全GPIO和软件上下文→最低供电门→单端/差分ADC粗校准→VREFINT测供电稳定→正式校准/供电复核→Follower/DAC使能及实际建立→发射关闭时的模拟检查→时钟/连续DMA及20 ms自检→暗场基线/噪声→保存结果并停采切段→自动100%发射→保光低速模拟检查→时钟/CH5差分新段与自检→有光静态基线/噪声→READY。

TIM16默认周期、高电平均1000 µs，所以PA6持续高，无PWM暗区。正常只校准ADC4次（单端/差分各2次），暗→有光不额外ADCAL；正常主采样有两个独立段。两阶段检查/统计分别有30 s预算，各需五帧参考稳定和十个连续统计窗、至少100,000点；不使用未经实测的绝对噪声上限，也不假设RC/DSP时间常数后就放行。

暗场结果保留在`StartupCal_GetResultForPhase(STARTUP_CAL_DARK, ...)`，有光结果保留在`...STARTUP_CAL_LIGHT...`。结果包含光源状态/配置、阶段、供电/配置/ADC代次、采样段、Q16基线/方差、Q8 RMS、极值和点数。`s_cal`显示当前阶段；改变光源、参数、段或电源会撤销当前适用性。点亮后暗场结果不再是当前背景基线，dark_cal_valid=0，而dark_cal_done=1。

有光阶段使用显式的停采保光诊断/启动入口，普通手动维护仍关闭发射。任何必要硬件故障、取消或有光检查/统计超时都不会提交有效结果；有光失败会关闭发射。DAC建立检查及有界重试、采样粗检失败后的STOPPED恢复已补齐。恢复后不默认空管或重新点亮；先命令6关闭发射，再命令13、arg0=1确认空管可重复完整流程。

移除临时OPAMP周期寄存器探针、ADC大故障快照、PWR/MX/CAN寄存器镜像、逐通道诊断时间戳及模拟旁路；保留结构化运行状态、错误原因/历史、关键采样计数、实时差分电压和有效诊断结果。旧旁路宏/构建参数会明确报错，不允许静默旁路。`.ioc`和生成区配置本轮未修改、没有配置覆盖补丁。

## 判别与控制

| 观测 | 正常最终结果 |
|---|---|
| `g_firmware_version` | `0.2.0-startup-static` |
| `s_app.startup_stage/calibration_phase` | 18 / 1（有光） |
| `s_app.hardware_ready/analog_ready/light_cal_valid` | 1 / 1 / 1 |
| `s_app.dark_cal_done/dark_cal_valid/measurement_ready` | 1 / 0 / 0 |
| `s_app.ready_mask/pending_mask` | 0x3FF / 0 |
| `s_emitter.enabled/period_us/high_us` | 1 / 1000 / 1000 |
| `s_adc.segment/calibrations` | 2 / 4，无额外维护或恢复时 |
| `s_adc.overruns/dma_errors/clock_errors/read_dropped` | 不新增 |
| `s_cal.phase/status/valid` | 1 / 3 / 1；基线除65536、RMS除256得到差分ADC码 |

命令1…14编号保留。命令6立即关闭且取消有光适用性；命令14取消当前自动流程，有光阶段同时关光。命令4/5可显式改PWM/开启发射，但撤销当前标定并进入RAW；普通命令2维护诊断关闭发射、切段并撤销结果。CAN可离线；当前没有实现检测/测速算法，因此measurement_ready保持0，不把静态标定通过当作光学响应已全面验证。

详细阶段/错误位/接口见[初始化时序](../../Docs/Startup_Sequence_Audit.md)、[驱动联调](../../Docs/Driver_Bringup.md)，本地生成的[PNG](../../Docs/Images/Initialization_Timing.png)及[SVG](../../Docs/Images/Initialization_Timing.svg)。

## 验证及边界

- `tools/selftest_drivers.py`：10个宿主测试可执行文件、55条PASS。覆盖完整暗/有光成功、分别保存结果、保光检查/启动、低噪声及高稳定噪声、漂移/阶跃、共模/削顶超时、DAC延迟/失败、OPAMP失败、20 ms自检恢复、取消过渡、有光断电/停钟/输出丢失/ADC错误、PWM修改、手动诊断、时间回绕以及原BUSY/覆盖丢样回归。
- 16个App/Common源文件通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；独立完整构建无警告。`.ioc`/生成ADC5差分配置一致性检查通过。
- 补充检查现有共享时序与CAN上报：编解码/时钟/归档/失败处理/首发顺序及检测板上报共6项PASS；`tools/test_shot_timing.py`的主机侧子项因本地缺少`ODW_Gimbal/Application/shot_host.c`及头文件无法编译，未更改或伪造这些外部文件。该主机测试限制不等于检测板全流程失败，也不宣称已完成主机联调。
- 本机未接板。后续需冷上电/NRST/软复位各20次，CAN断开仍完成本地两阶段，观察PA6从暗场低到标定后持续高、验证有光共模/余量/噪声及遮挡恢复。用户确认的旧板端现象不替代本版上板验收。

| 内存项目 | 结果 |
|---|---|
| text / data / bss | 44,469 / 472 / 22,040字节 |
| Flash装载末址 | 0x0800AF90 < 0x0801C000 |
| ADC DMA环 | SRAM1 0x200001D8，16,384字节NOLOAD |
| SRAM1预留末址 / 剩余 | 0x200057F0 / 26,640字节，包含链接脚本堆栈预留 |

```powershell
py -3 tools/check_adc_configuration.py
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/startup-static-20261231/.build
py -3 tools/check_driver_build.py release/startup-static-20261231/.build/Shoot_Detect_CMZY26.elf
py -3 tools/package_release.py release/startup-static-20261231/.build release/startup-static-20261231
```

后续更改使用全新release目录；打包脚本拒绝覆盖不同内容的已发布镜像。没有Flash参数写入、提交或推送操作。
