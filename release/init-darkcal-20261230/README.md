# 0.1.5-init-darkcal

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

按批准的初始化与暗场标定计划实现。当前电脑未连接板卡或调试器；本版仅完成本地编译和模拟寄存器验证，没有上板、烧写、提交或推送。

## 本版行为

取消初始化前统一等待2秒、等待CAN以及等待外部触发时钟才校准ADC的做法。顺序为：

**安全GPIO/软件上下文 → 电源最低门 → ADC内核粗校准 → VREFINT实测VDDA稳定 → 正式校准和复核 → OPAMP/DAC与低速前端检查 → 两个外部时钟窗口 → CH8 DMA和20 ms采样自检 → 暗场基线/噪声标定。**

开机空管是已确认使用约定；发射保持关闭。CAN允许离线，故障另报通信状态。标定只对应包含环境光的背景，`measurement_ready`恒0，不声称已实现有光检测、测速或光学响应校准。无Flash持久化。

- ADC内核初始化与Start分离；普通32点通道诊断不再次硬件校准；新增VREFINT/CH0掩码8，保留原CH5/6/8索引。
- 暗场每窗至少10,000点、10窗；只接收最终校验通过的摘要，BUSY不重复计数。保存基线Q16、方差Q16、RMS Q8和工况/采样配置/源段，复核后提交RAM结果。
- 削顶、漂移或噪声变化不满足条件时不通过；不设未经实测的绝对噪声上限。前端检查与标定共用30秒活动任务预算，成功结果不会在30秒后自动失效。
- 维护、停止、故障或发射变化撤销旧结果适用性。命令13的arg0必须为1，表示显式确认空管并应用待配置；命令14取消并在电气条件允许时进入RAW。
- GPIO早期低电平接管，PA6关闭态主动输出低；DAC在正常供电下开启后保持开启。ADC恢复仅复位ADC1，不复位DMA控制器或DAC。
- 生成区只改USER CODE；CAN MX初始化失败有专属可返回路径，其它必要MX失败仍安全停机。`.ioc`、旧release、根build、CSV和用户Ozone配置未覆盖。

## 文件与校验

`Shoot_Detect_CMZY26.hex; artifacts/Shoot_Detect_CMZY26.{bin,elf}`，对应SHA-256见`SHA256SUMS`。ELF含符号/调试信息；BIN起始地址0x08000000。应用Flash限制0x0801C000，设置/标定区保留且本版不写。

[本地生成时序PNG](../../Docs/Images/Initialization_Timing.png) · [可缩放SVG](../../Docs/Images/Initialization_Timing.svg) · [完整初始化说明](../../Docs/Startup_Sequence_Audit.md) · [命令和观测](../../Docs/Driver_Bringup.md)

图的生成命令为 `py -3 tools/draw_initialization_timing.py`，使用本地Python/Pillow/微软雅黑字体，不依赖在线绘图服务。

## 本地验证

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/init-darkcal-20261230/.build
py -3 tools/check_driver_build.py release/init-darkcal-20261230/artifacts/Shoot_Detect_CMZY26.elf
```

全部7个测试程序、28条PASS。应用、ADC/时间、电源/CAN、标定模块使用真实实现，硬件边界使用窄HAL/寄存器替身；另编译真实board_boot验证GPIO、复位证据及只有CAN MX失败可返回。覆盖慢供电/时钟、非法VREFINT校准值、CAN失败、可选资源错误、ADC硬件超时/恢复、低速转换间隔保护、DMA窗口BUSY/覆盖、标定数学/削顶/漂移/取消/段变化、采样自检失败、维护恢复和时基回绕。

App所有C文件额外通过ARM GCC的`-Wall -Wextra -Wshadow -Werror`检查；完整构建无编译警告。检查生成区USER CODE以外内容与原文件一致，App源文件均登记且文件名唯一，SVG为有效XML。

| 链接检查 | 结果 |
|---|---|
| text / data / bss | 41,131 / 424 / 21,432 字节 |
| Flash所有装载节末址 | 0x0800A258 < 0x0801C000 |
| ADC DMA环 | SRAM1 0x200001A8，16,384字节NOLOAD |
| SRAM1预留末址 / 剩余 | 0x20005560 / 27,296字节，包含链接脚本堆/栈预留 |
| 版本字符串 | `0.1.5-init-darkcal`；实际日期见`g_firmware_build` |

## 以后上板的判别和限制

确认版本后观察 `s_app.hardware_ready/analog_ready/dark_cal_valid/measurement_ready`，暗场正常为 **1/1/1/0**；`startup_stage=11`。完整默认就绪位为0xFF，CAN独立，离线时`s_app.faults`可含bit17，不能据此认定本地ADC失败。新增结构`s_board/s_power/s_clock/s_cal`可手工添加Watch；本轮保留原监视配置。

电源等待超时bit21、前端/标定失败bit22、时钟等待超时bit23。查看各模块阶段、原因和首次失败证据；超时不得被解释成已确认的物理根因。标定超时仍可保留原始采样，重新标定必须命令13显式确认空管。

冷启动/NRST/软件复位各20次、真实供电和TIA/参考节点波形、复位保持期EN/DIM电平、实际统计阈值与最坏主循环/DSP耗时均待台架验证。默认稳定阈值是v1工程值。若复位期EN/DIM浮动，硬件侧补10 kΩ下拉；软件GPIO无法覆盖复位保持期。
