# 0.7.1-gate-shadow

`feature/photogate-dsp-40` 的 SHADOW 开发版修正构建，内容同 0.7.0（单光门1–40 m/s流式DSP检测，
默认SHADOW、暂定参数包、不授予正式速度、不自动写Flash），并修复实板复位后约 0.2 s 出现的
`0x80000` ADC 流故障：

- **修复**：`GateDetector_OnSamples()` 原对每个样本以 O(W4)+O(W16) 循环重算双窗和，
  64 点半字切片在 Cortex-M4 `-Og` 下耗时可达约 1.2 ms，导致采样轮询超时触发
  `ADC_FAULT_CLOCK_SNAPSHOT_STALL`（`s_adc.fault_reason=3`）及覆盖丢样。现改为 W4/W16
  各自 O(1) 滑动窗和更新（同一数学定义与整数结果），宿主64包回放与逐点切片校验保持完全一致；
  实板预期 `s_adc.slice_max_us/poll_max_us` 明显下降，不再触发流故障。
- **修复**：重命名 `gate_detector.c` 内部静态状态为 `s_gate_detector`，消除与全局观测结构
  `s_gate` 的符号重名，Ozone 监视 `s_gate` 现在直接指向指标结构（`s_gatecal` 不变）。
- 重新验证：`selftest_drivers.py` 92条PASS；宿主64包C流式回放敏感/名义均 pairs62/62、
  形状通过62/62、valid_exact_one56/56、交点/宽度误差≤0.000014样本、切片1/7/64一致、failures=0；
  `check_adc_configuration.py` PASS；ARM零警告；`check_driver_build.py` PASS。

- 固件版本：`0.7.1-gate-shadow`；构建标识：`Jan  2 2027 16:09:29`
- ELF SHA256：`53a0087a23823dadd13542be2701f598aa5b9d565fe02b4b3a0b951d4389ac10`
- HEX SHA256：`5d7e5144508e72806f75958b4aa131130f6763ca33307f5ef5d0c4f7ae1d505e`
- BIN SHA256：`3449ac0076207eb4a7c572ce8d8ae6e68de2564764bd9c4d73769e0532d3a59e`
- 镜像末址 `0x08013950`（<0x0801C000）；DMA环 `0x20000250+16384`；SRAM1预留至 `0x20008830`，余14288 B；
  text 79610/data 592/bss 34272（<6144 B检测新增静态RAM预算；应用区<112 KiB）。
- 内置冻结暂定参数包 CRC32 `0x76B818A4`，SHA256 `f01dc942b0263de6…`，`profile_id=1`、
  算法ID `0x00010001`、FIR1、模板1、装配1、flags=`PROVISIONAL|SENSITIVE|GUARD`（`speed_authorized=0`）。

## 发布文件

| 文件 | 用途 |
|---|---|
| [Shoot_Detect_CMZY26.hex](Shoot_Detect_CMZY26.hex) | 应用区烧录镜像，起始0x08000000（请手工烧写本版；旧0.7.0有轮询超时缺陷） |
| [artifacts/Shoot_Detect_CMZY26.elf](artifacts/Shoot_Detect_CMZY26.elf) | Ozone符号；`s_gate`指标在0x20007A90、`s_gatecal`在0x20007A30、`s_app`在0x20007BD0 |
| [artifacts/Shoot_Detect_CMZY26.bin](artifacts/Shoot_Detect_CMZY26.bin) | 二进制镜像，基址0x08000000 |
| [SHA256SUMS](SHA256SUMS) | 发布文件SHA256 |

详细功能、协议、参数包与未完成硬件项见 `Docs/Photogate_DSP_40_Implementation_Status.md`、
`App/README.md` 和 `release/gate-shadow-v0.7.0/README.md`（本版未改协议/命令/Flash格式）。
**未连接/烧写硬件；真实板动态共模、新独立速度验收与台架验收仍待完成，正式速度资格仍为0。**
