# 0.1.6-supply-topology

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

修正0.1.5对本板最低供电条件的门控。仅本地编译和寄存器模拟验证，未连接或烧写板卡。保持原初始化、VREFINT实测、前端检查、暗场标定、CAN离线和DAC常开流程。

## 原因与修改

用户CSV显示`s_power.sr2=33024=0x8100`：PVDO=0、PVMO4=1。应用在POWER_WAIT驻留约92秒，手写ADC校准/诊断次数都为0。`vdda_mv=0`只是尚未测量，不能据此认定实际VDDA为0或ADC参考失效。PVM4持续置位的物理原因尚未确认。

本板VDDA/VREF+由VDD的3.3V经L9供给，属于同源接法；RM0394 §5.2.3允许这种拓扑不启用PVM确认电源存在。原版把独立VDDA的PVM4流程无条件施加到本板，使该状态下永远得不到VREFINT实际读数。

- 默认`BOARD_VDDA_INDEPENDENT=0`：最低门使用PVD，关闭PVM4。
- 独立模拟电源编译变体`=1`：仍使能并严格检查PVM4。
- 两种配置都读回并核验监测器设置。最低门只是允许ADC粗测；后续VREFINT工厂值、3.0–3.6V范围、100ms极差≤10mV、正式校准、前端/暗场结果资格均保留。
- 新增`s_power.cr2/status_gate_mask/blocking_flags/config_valid/vdda_independent/pvm4_enabled`；失败快照追加CR2和独立有效位，合法SR2=0不再被当作“尚未记录”。

详细证据和边界见[电源门调查](../../Docs/Power_Gate_Investigation_20261230.md)。[更新的时序图](../../Docs/Images/Initialization_Timing.svg)由本地Python生成。

## 本地验证

`py -3 tools/selftest_drivers.py`：9个测试可执行文件、31条PASS。新增两种拓扑的最低门、原始0x8100状态、PVD真实阻止启动、配置读回失效、零值失败快照保留和实际应用链路回归；原供电不足/非法VREFINT/ADC超时用例继续通过。

App全部C文件通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；全新独立目录完整构建无编译警告。Flash/SRAM/DMA门检查通过：

| 检查 | 结果 |
|---|---|
| text / data / bss | 41,206 / 424 / 21,464字节 |
| Flash装载末址 | 0x0800A2A0 < 0x0801C000 |
| ADC DMA环 | SRAM1 0x200001A8，16,384字节NOLOAD |
| SRAM1预留末址 / 剩余 | 0x20005580 / 27,264字节，已计入链接脚本堆/栈预留 |

```powershell
make -s -j8 BUILD_DIR=release/supply-topology-20261230/.build
py -3 tools/check_driver_build.py release/supply-topology-20261230/artifacts/Shoot_Detect_CMZY26.elf
```

`Shoot_Detect_CMZY26.hex; artifacts/Shoot_Detect_CMZY26.{bin,elf}`的SHA-256见`SHA256SUMS`。BIN加载地址0x08000000。无.ioc/生成区修改，不覆盖0.1.5产物、根build、CSV或用户Ozone配置。

## 复测判别

以后烧写时确认`g_firmware_version="0.1.6-supply-topology"`。默认应见`vdda_independent=0`、`pvm4_enabled=0`、`status_gate_mask=0x0800`、`config_valid=1`；`cr2 & 0x0F`应为0x0D。不能再用已禁用PVM的状态位推断电压。

正常应离开startup_stage=0，`s_adc.calibrations/diagnostic_groups`开始增长，并取得真实`s_app.vdda_mv`。若仍bit21，先看blocking_flags和config_valid，再区分实测电压不合格；若ADC自身超时，检查failure_stage并测MCU pin5 VDDA对地电压。此修改不证明PVM异常必为误报，也不证明L9和实际供电无故障。
