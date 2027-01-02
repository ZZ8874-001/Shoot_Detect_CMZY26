# 0.7.4-clock-origin

修复真实SampleClock与PulseOut联合模拟发现的时间原点不一致：全局tick跨段累计，硬件TIM1/TIM15清零后必须减本段基数B再生成CCR和DMA下降比较值；ISR迟到检查同样使用段内坐标。

本镜像基于当前`feature/photogate-dsp-40`工作树，HEAD `ebec0f63c4c9011510d074a385d8d7377cd2f41a`，含已有未提交D0/D1/D2通信与标记实现及当前共享记录器。版本缺省SHADOW，正式速度资格仍为暂定；未因本次修复改变采样率、DSP阈值、IOC、Core或链接脚本。

## 结果

| 场景 | 旧提交复现 | 本版真实驱动联合模拟 |
|---|---|---|
| 原点B=0 | 30 ms | 30 ms |
| 探测累计2000 tick后新段 | 50 ms | 30 ms |
| B=100000后新段 | 双路撤销布防 | 双路正常上升/下降 |
| 完整启动第2段、Flash恢复第4段 | 旧版不能据此保证预约兑现 | 两路实际模拟边沿与CAN目标一致 |
| D2按需同步标记 | 同样受比较原点错误影响 | CAN 0x43目标Q8与两路模拟边沿一致 |

脉宽50 µs。检测正式目标保留ceil到整数tick，模拟相对各自原始估计延迟为30 ms至不足30.010 ms。跨代次排队或已布防事件作废，不能在新段复用。

- `tools/selftest_drivers.py`：130条PASS（含14个真实时钟/脉冲场景、真实PulseOut全应用及D1/D2通信）。日志在`.build/selftest.log`。
- ARM完整独立构建零警告，六个相关源文件另通过`-Wall -Wextra -Werror`语法检查；ADC生成配置检查通过。
- image end `0x08015110 < 0x0801C000`；16 KiB ADC DMA `0x20000250+16384`；SRAM1预留末址`0x20008D58`，余12968 B；text/data/bss=85691/592/35592 B。
- 上一版默认参数自检、计数、测速与抗干扰正常为用户反馈；本版修复尚未烧板或做示波器/CAN压力验收，不能把模拟输出时间当作实测物理精度。

## 文件与校验

- [HEX](Shoot_Detect_CMZY26.hex)：`c51aab3caa88df457a6aa9a176088ff36f51a18938bfb9537a59ee22c4b93c9a`
- [ELF](artifacts/Shoot_Detect_CMZY26.elf)：`7472c506a8e0e04b89b4b5e708c5974a91b3c7c0eaf0b36983cb6ec402734d1d`
- [BIN](artifacts/Shoot_Detect_CMZY26.bin)：`c05261161b978cd52097add1a8e6c751f331df330ea05e3ed2f3b428810950ef`
- [发布SHA256清单](SHA256SUMS)、[关键源码SHA256清单](SOURCE_SHA256SUMS)

Ozone入口随打包对齐本版ELF，BIN/ELF仅置artifacts；所有MAP/O/D/LST及验证日志位于被Git忽略的`.build/`。旧版本镜像保持原字节；未commit、push或烧写。

详见[原点修复与回归说明](../../Docs/Clock_Pulse_Time_Origin_Fix.md)和[当前同步协议](../../Docs/Shot_Timing_Alignment_Status.md)。原约11.93小时检测计数回绕暂缓项仍未修复；高速TIM1及PA8改线仍是后续计划，本次未实施。
