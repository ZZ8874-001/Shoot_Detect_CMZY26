# ADC读取重试修复构建

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

历史版本：`0.1.1-adc-read-retry`。本次确认并修复消费后校验把正常快照BUSY误当成窗口失效、主动跳过有效样本的问题。模块观测量在后续`0.1.2-grouped-metrics`改为结构体，当前镜像请使用对应独立构建。硬件参数保持用户保存的DMA2_CH3、100 k输出/s、4x过采样右移2不变。

完整分析见[ADC drop调查](../../Docs/ADC_Drop_Investigation_20261228.md)。原CSV和用户原`build/`均保留，本目录为独立新构建；未烧板或上板复测。Ozone需要加载本目录`artifacts/Shoot_Detect_CMZY26.elf`，与实际烧写的ELF保持一致，避免继续使用原build中的旧符号/镜像。

验证结果：

- 旧代码定向复现失败：仅在末次一致快照中注入一个普通触发，就会增加read_dropped，硬件错误仍为0。
- 新代码128次竞争回归通过：消费前、视图获取、读取后及最终校验都只重试、保留游标、后续只提交一次。
- 真实历史覆盖及原有ADC恢复、诊断超时、级联回绕、脉冲、DAC/PWM和CAN自测全部通过。
- 完整GCC构建无警告；App通过`-Wall -Wextra -Wshadow -Werror`；本次修改文件空白检查通过。全仓库空白检查仍有用户此前CubeMX生成的Makefile时间戳行尾空格，本次未改此文件。
- text/data/bss：31,261 / 16 / 20,272字节；镜像末址`0x08007A30`低于设置区`0x0801C000`。
- ADC环16 KiB位于SRAM1`[0x20000010,0x20004010)`，静态和预留空间后仍余28,864字节；未测栈高水位。

复测重点：至少运行90秒，`s_adc.read_dropped`与`s_adc.read_overwritten`应保持0，ADC/DMA/clock错误应为0，segment不变；`s_adc.snapshot_busy`与`s_adc.read_retries`允许增长。观察`s_adc.backlog_max`，应远低于8160点。一次Watch表各行不是原子读取，计数差只看趋势。

原记录CH8全为4095，请独立核查模拟范围；这与本次软件误丢弃分开处理。

复现命令：

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/adc-read-retry-fix-20261228/.build
py -3 tools/check_driver_build.py release/adc-read-retry-fix-20261228/artifacts/Shoot_Detect_CMZY26.elf
```
