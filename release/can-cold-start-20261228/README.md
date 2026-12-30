# CAN冷启动诊断与非阻塞启动构建

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

版本：`0.1.3-can-startup`。修复应用把一次CAN启动失败永久锁存、后续同步恢复也不再就绪的问题；同步等待改为主循环非阻塞推进，1秒超时记录一次当前故障，迟到就绪可清当前故障并保留历史。ADC独立继续启动和消费。新增`s_can.startup_*`、`s_can.failure_*`及`s_app.reset_csr`帮助冷启动定位。

原`s_can.errors/last_error`只由运行时IRQ更新，不能反映旧版本启动失败。硬件冷启动物理原因尚未确认，需要新失败快照或PA11/电源波形。未修改`.ioc`，未烧写；使用本目录固件时需加载匹配ELF。调查及判读见[冷启动调查](../../Docs/CAN_ColdStart_Investigation.md)。

验证命令：

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/can-cold-start-20261228/.build
py -3 tools/check_driver_build.py release/can-cold-start-20261228/artifacts/Shoot_Detect_CMZY26.elf
```

自测包含CAN HAL状态/过滤器/通知失败（含错误码0）、25 ms迟到、1秒超时和随后恢复、未就绪拒绝收发，以及应用当前故障清除/历史保留、ADC独立运行和复位原因锁存。原ADC、脉冲、DAC/PWM和CAN队列用例继续通过。硬件需复测断电、NRST与软件复位，不能用宿主模拟结果代替上电波形。

完整构建无警告，App通过`-Wall -Wextra -Wshadow -Werror`；5组宿主测试、其中应用包含两个独立启动场景，共6条PASS记录。text/data/bss为30,954/248/20,144字节；镜像末址`0x080079E8`低于设置区`0x0801C000`。ADC环`[0x200000F8,0x200040F8)`仍为16 KiB SRAM1，静态和预留后余28,760字节。
