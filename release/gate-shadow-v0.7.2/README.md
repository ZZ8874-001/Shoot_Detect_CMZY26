# 0.7.2-gate-shadow

`feature/photogate-dsp-40` SHADOW 开发版性能修正构建（协议/参数包/Flash 格式同 0.7.0/0.7.1）。

## 本版修复

- `GateDetector_OnSamples()` 64点半字切片回调仍偏慢：0.7.1 每样本每尺度仍通过函数调用
  `Cross_Process` 并循环更新两个尺度，实板流式吞吐约75 kS/s（100 kS/s下主循环积压到
  DMA环上限后周期性覆盖丢样），表现为 `s_gate.stream_losses` 持续上涨、
  `detector_ready/output_ready` 反复清零、`filtered_points` 增长慢于时间。
- 0.7.2 将 W4/W16 滑动窗和更新完全展开、`Fir5Y`/`Cross_Process` 强制内联、
  4个越限状态机直接展开调用，每样本路径无函数调用（仅在真正产生峰/提交时调用
  `Peak_Add/Peaks_Commit`），并把切片级计数/索引写回合并为循环外一次；数学/整数结果
  与参考不变。宿主64包回放与逐点切片校验仍全部通过（敏感/名义 pairs62/62、
  形状通过62/62、valid_exact_one56/56、最大误差0.000014样本、failures=0）。
- 保留 0.7.1 修复：`s_gate_detector` 内部静态改名，Ozone `s_gate` 直接指向全局指标结构。

## 版本与校验

- 固件版本：`0.7.2-gate-shadow`；构建标识：`Jan  2 2027 16:27:56`
- ELF SHA256：`1416af95fd418a0d2e1717fea96e14e03abfcafa345b64cf62a08724204850f9`
- HEX SHA256：`465bb007c65d528bdaf476e9e09fd9d32ddb6fd0233d5af8525e6458d770e830`
- BIN SHA256：`157b7bb55e5ad20053b16585b2cfb59dc08fbe83dca82a9aebaefc82f44812ee`
- 镜像末址 `0x08013C70`（<0x0801C000）；DMA环 `0x20000250+16384`；SRAM1预留至
  `0x20008830`，余14288 B；text 80410/data 592/bss 34272；符号地址：
  `s_app=0x20007BD0`、`s_gate=0x20007A90`、`s_gatecal=0x20007A30`。
- `selftest_drivers.py` 92条PASS；ARM GCC零警告；`check_driver_build.py` PASS。

## 发布文件

| 文件 | 用途 |
|---|---|
| [Shoot_Detect_CMZY26.hex](Shoot_Detect_CMZY26.hex) | 应用区烧录镜像，起始0x08000000（请烧写本版；0.7.0/0.7.1有回调吞吐缺陷） |
| [artifacts/Shoot_Detect_CMZY26.elf](artifacts/Shoot_Detect_CMZY26.elf) | Ozone符号 |
| [artifacts/Shoot_Detect_CMZY26.bin](artifacts/Shoot_Detect_CMZY26.bin) | 二进制镜像，基址0x08000000 |
| [SHA256SUMS](SHA256SUMS) | 发布文件SHA256 |

其余功能、协议、参数包与未完成硬件项见 `release/gate-shadow-v0.7.0/README.md`、
`Docs/Photogate_DSP_40_Implementation_Status.md` 与 `App/README.md`。
**未连接/烧写硬件；正式速度资格仍为0（暂定包 speed_authorized=0），SHADOW默认无正式输出。**
