# 0.1.9模拟检查旁路

本轮增加用户明确要求的编译宏旁路，用于PA0/PA1模拟输入尚不满足检查条件时继续连续采样及其它台架验证。默认关闭，已提供开启版本。未修改.ioc或生成区配置，未连接调试器、未烧板。

## 选择镜像

| 目录 | 宏值 | `g_firmware_version` | 用途 |
|---|---:|---|---|
| `bypass/` | 1 | `0.1.9-analog-bypass` | 当前台架验证：一帧有效诊断后继续时钟、DMA和20 ms自检，进入RAW |
| `normal/` | 0 | `0.1.9-analog-check` | 默认完整模拟检查及暗场流程 |

各目录直接放`Shoot_Detect_CMZY26.hex`，BIN和ELF另放各自的`artifacts/`，BIN从0x08000000开始。用于本次旁路验证的镜像是`bypass/Shoot_Detect_CMZY26.hex`；Ozone加载`bypass/artifacts/Shoot_Detect_CMZY26.elf`。MAP和中间文件归档于被Git忽略的`.build/normal/`或`.build/bypass/`。本次仅整理路径，镜像内容不变。

## 旁路范围与读回

宏在`App/startup_config.h`：`APP_ANALOG_CHECK_BYPASS`，默认0，改1重编译；或通过构建参数`ANALOG_CHECK_BYPASS=1`覆盖。0/1以外编译报错。必须为不同宏值使用独立BUILD_DIR。

旁路参考电压偏差、单端输入/差分码护栏、共模范围和五帧参考稳定等待；先取得有效诊断，保留读数和未满足mask。供电最低门及实测VDDA、配置、ADC校准/等待、外部时钟、DMA/连续性和采样自检仍生效。旁路没有30秒模拟超时等待，不因跳过模拟验收新增bit22。

开启版预期：`s_app.analog_bypass_enabled=1`、首次诊断后`analog_bypass_active=1`，采样自检成功后`startup_stage=12`、`boot_status=1`、`hardware_ready=1`。`analog_ready/dark_cal_valid/measurement_ready`保持0，不提交暗场；命令13在旁路镜像中也只重新检查并回RAW。DAC/PWM/脉冲等显式台架入口继续按原有硬件条件放行。

`s_app.analog_check_faults`为最近模拟未满足项，`analog_bypassed_faults`为开机累计旁路项：0x01参考偏差、0x02单端护栏、0x04差分护栏、0x08共模越界、0x10参考稳定窗未完成/未满足。CSV中PA0=2039、PA1=138的情况预计0x18。即使正常输入，旁路首帧不足五帧也会有0x10；这不是已测出漂移。

完整说明见[宏旁路](../../Docs/Analog_Check_Bypass.md)、[联调](../../Docs/Driver_Bringup.md)，更新后的[初始化简图](../../Docs/Images/Initialization_Timing.png)标出了旁路分支。输入共模超限时，RAW用于检验数据流，不作为模拟精度或共模抑制已合格的证据。

## 本地验证

- `.ioc`及生成代码一致性检查通过：CH5 Differential/12.5周期/单rank，Follower保留。
- 默认版完整回归加旁路13个场景，共10个宿主测试可执行文件、48条PASS。新增场景覆盖CSV低共模、参考/单端/差分越界、默认输入、供电/时钟/配置/转换失败不旁路、采样自检丢样和运行DMA错误仍报故障，以及维护/显式重请求/停启。旁路RAW超过30秒仍不误报模拟超时，也不生成暗场。
- 两种宏值的14个App源文件均额外通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；两种完整构建无警告。
- Flash/SRAM/DMA布局门均通过；DMA环16,384字节NOLOAD位于0x20000270，SRAM1预留末址0x200056D0，剩余26,928字节（含链接脚本堆栈预留）。

| 构建 | text / data / bss | Flash装载末址 |
|---|---|---|
| normal | 42,587 / 624 / 21,600字节 | 0x0800A8D0 |
| bypass | 42,612 / 624 / 21,600字节 | 0x0800A8E8 |

两者均低于应用边界0x0801C000，不涉及Flash保留区写入。

```powershell
py -3 tools/check_adc_configuration.py
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/analog-bypass-20261231/.build/normal ANALOG_CHECK_BYPASS=0
make -s -j8 BUILD_DIR=release/analog-bypass-20261231/.build/bypass ANALOG_CHECK_BYPASS=1
py -3 tools/package_release.py release/analog-bypass-20261231/.build/normal release/analog-bypass-20261231/normal
py -3 tools/package_release.py release/analog-bypass-20261231/.build/bypass release/analog-bypass-20261231/bypass
py -3 tools/check_driver_build.py release/analog-bypass-20261231/normal/artifacts/Shoot_Detect_CMZY26.elf
py -3 tools/check_driver_build.py release/analog-bypass-20261231/bypass/artifacts/Shoot_Detect_CMZY26.elf
```

`SHA256SUMS`覆盖两组HEX/BIN/ELF及本README；`SOURCE_SHA256SUMS`保留当时关键源文件和生成配置的快照校验。后续按[发布约定](../README.md)使用全新版本目录，MAP/O/D/LST等全部忽略。根build、CSV及用户Ozone配置保持。软件测试不能替代板端验证。
