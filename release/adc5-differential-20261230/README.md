# 0.1.8-adc5-differential

ADC主流对齐用户已生成的CH5 Differential序列：PA0为参考正端，PA1为TIA负端。保留OPAMP1 Follower，CH8不参与连续采样、自动模拟检查或暗场标定。无USER CODE配置覆盖或运行时配置兜底；发现.ioc与生成代码不一致就报告并停止依赖步骤。未烧板、未连接调试器。

## 主要变化

- CH5差分单rank、12.5周期、4x右移2、100 k结果/s；DMA2_CH3、16 KiB环和触发/时间戳关系保留。原始码0…4095，零差分约2048，极性为PA0−PA1。近似差分µV=(码−2048)×VDDA_mV×1000/2048，单端诊断仍使用原比例。
- 每轮非阻塞校准依次执行单端、差分ADCAL，两套因子都有效才放行；粗测和正式校准共4次，single=2、differential=2。维护切换不增加校准次数。
- 自动低速检查掩码27，包含单端CH5/CH6、VREFINT和差分CH5；增加VDDA/2±180 mV共模边界。CH8仅保留旧显式维护位4，不否决差分启动。时分单端诊断不保证运行时快速共模合格。
- 命令1…14编号保持；命令2新增差分位16，24为差分+VREFINT，27不含CH8，31为全项；15仍为原四项单端诊断。先解除CH5差分占用再独立转换CH6，最后恢复差分新段、丢首组。
- 新增`s_app.diag_diff5/diag_diff_uv/diag_diff5_ms/common_mode_mv/common_mode_ok`，以及`s_adc.calibrations_single/differential/calibration_factor_single/differential/stream_channel/stream_differential/adc_difsel/last_diff_uv`。ADC标定结果上下文保存channel/differential/zero_code。
- DAC仍常开，COMP2默认关闭；COMP2仍看PA3参考跟随器，不代表ADC差分主信号。CAN离线、超时RAW、暗场及丢样诊断语义保留。

完整接口与边界见[差分对齐](../../Docs/ADC5_Differential_Alignment.md)、[驱动联调](../../Docs/Driver_Bringup.md)。已同步本地[初始化PNG](../../Docs/Images/Initialization_Timing.png)与[SVG](../../Docs/Images/Initialization_Timing.svg)。

## 验证结果

`tools/check_adc_configuration.py`通过：.ioc和生成区rank1均为CH5差分/12.5周期，Follower保留；不接受USER CODE二次赋值掩盖生成漏改。宿主9个测试可执行文件、35条PASS；覆盖两套校准/超时恢复、两种差分极性、旧单端诊断兼容、恢复DIFSEL和DMA、上下共模越界、CH8饱和不影响自动启动、配置变化撤销标定及原连续性回归。

14个App源文件额外通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；完整独立构建无警告，内存门通过：

| 项目 | 结果 |
|---|---|
| text / data / bss | 42,536 / 624 / 21,584字节 |
| Flash装载末址 | 0x0800A898 < 0x0801C000 |
| ADC DMA环 | 0x20000270，16,384字节NOLOAD，SRAM1 |
| SRAM1预留末址/剩余 | 0x200056C0 / 26,944字节，包含链接脚本堆栈预留 |

```powershell
py -3 tools/check_adc_configuration.py
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/adc5-differential-20261230/.build
py -3 tools/package_release.py release/adc5-differential-20261230/.build release/adc5-differential-20261230
py -3 tools/check_driver_build.py release/adc5-differential-20261230/artifacts/Shoot_Detect_CMZY26.elf
```

`Shoot_Detect_CMZY26.hex`及`artifacts/Shoot_Detect_CMZY26.{bin,elf}`为本版产物；BIN从0x08000000开始。`SHA256SUMS`覆盖三个镜像及本README；`SOURCE_SHA256SUMS`保留当时关键源文件和生成配置快照。MAP和中间文件在被Git忽略的`.build/`。后续使用全新版本目录，见[发布约定](../README.md)；本次仅整理路径，固件字节不变。

## 上板判别

1. `g_firmware_version`必须为`0.1.8-adc5-differential`；正常启动`calibrations=4`、single/differential均2；流运行时`DIFSEL[5]=1/[6]=0`、rank1=5，OPAMP mode=3。
2. 两输入约1.65 V短接时，差分码近2048、近似差分电压近0；实际失调以标定为准。小幅改变两侧差值核验极性；不要使任一引脚越过电源范围或共模限制。
3. 检查硬件/模拟/暗场就绪为1/1/1，measurement_ready恒0；连续数据流100 kS/s，无新增overrun/DMA/clock/read-drop。运行中没有自动通道诊断。
4. 显式单端维护诊断后恢复CH5差分新段；DAC保持开启，旧暗场无效，必须确认空管后命令13重标定。

这些为后续台架项目。本机未连接板卡，本次没有验证差分噪声、真实共模抑制或模拟带宽。
