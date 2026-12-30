# 驱动底座验证构建

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

本目录是 `0.1.0-drivers` 的软件验证产物，未烧写、未上板验收，不是完成物理检测标定的发布版。

固件位于 `./`：ELF（带调试符号）、HEX、BIN、MAP 与编译清单。入口和调试步骤见 [驱动联调说明](../../Docs/Driver_Bringup.md)。

已实现 ADC1 CH8 4x 过采样右移2、DMA2_CH3循环、TIM1/TIM15硬件级联及双路脉冲、常开DAC、非阻塞TIM16、原始CAN队列和维护诊断。发射上电关闭，无自动CAN发送或检测脉冲；检测/测速、业务协议、Flash写入尚未实现。

验证命令：

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/driver-bringup-20261228/.build
py -3 tools/check_driver_build.py release/driver-bringup-20261228/artifacts/Shoot_Detect_CMZY26.elf
```

宿主测试覆盖真实驱动的启停次序、诊断成功和超时恢复、首组丢弃、样本覆盖、整圈缺失、边界停钟、32位回绕、脉冲DMA重装、两路并发、队列边界、DAC常开、PWM更新和CAN超时。寄存器模拟不证明硬件时序、实际降噪量、光学极性、模拟恢复或物理事件延迟。

链接区域：固件112 KiB、设置预留4 KiB、校准预留12 KiB；ADC环16 KiB明确位于SRAM1。上板判别先读取`g_firmware_version`、`s_adc_config_faults`、`s_app_boot_status`，再依文档验证PA15/PB3及样本统计。保留用户手动生成的`.ioc`，重生成时检查`app.mk`和USER CODE接入。
