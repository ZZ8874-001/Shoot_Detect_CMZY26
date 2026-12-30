# 0.1.7-opamp-evidence

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

为排查PA0–PA1短接后CH8近满量程、反复校准及ADC连续性故障，增加实际寄存器和首个故障证据。**没有改变OPAMP增益/路由、初始化控制流程或保护阈值，也没有宣称已经修复模拟饱和。** 本机没有板卡或调试器，本版未烧写。

## 已复核的数值与边界

用户给出CH5=2041、CH6=2044，按VDDA=3.304V换算，输入码差3约为2.421mV；若存在2倍闭环差模传输，输出差值约4.841mV，不能用这个差值解释近电源轨输出。

当前PGA档位2是同相闭环增益设置，不是PA0–PA1间的差模增益。普通同相PGA2对CH5=2041的理想输出约4082码，接近记录的4075码；这只提示应读回实际路由，不证明实际VMSEL值或唯一故障原因。当前PA1连接外部反馈/滤波节点，不能直接套用普通同相或已撤回的差分传输公式。

已核查HAL：L432上本项目使用的两种analog GPIO模式都设置MODER=11，ASCR控制分支不针对该芯片编译；未发现运行时写PGA增益/选择器的代码。最新快照中rank1=CH8、过采样4x右移2正确。详见[OPAMP调查](../../Docs/OPAMP_Input_Routing_Investigation.md)。

## 新增观测

在Ozone展开`s_adc`，查看：

| 字段 | 当前预期/用法 |
|---|---|
| `opamp_csr` | 实际CSR读回，通常0x80000009，只读位可能额外置位 |
| `opamp_config_matches` | 实际配置与初始化期望按有效位比较，应为1；不会自动修正不一致 |
| `opamp_mode/opamp_pga_gain/opamp_vm_sel/opamp_vp_sel` | 当前应为2/2/0/0；gain只在PGA模式有效，并非差模增益 |
| `opamp_expected_csr/opamp_config_mask` | 软件期望和比较掩码，方便核对只读位/无关位 |
| `fault_reason` | 0尚无故障；1驱动/阶段失败；2IRQ；3快照忙且无进展超时；4轮询间隔失效；5DMA剩余计数越界；6触发/DMA进度不一致；7DMA无进展；8样本越界；9最低供电门失效 |
| `fault_ms/fault_segment/failure_stage` | 首个故障发生时间、段及ADC阶段 |
| `fault_adc_cr/isr/cfgr/fault_hal_error` | 停钟/关闭DMA前ADC寄存器与HAL错误 |
| `fault_dma_ccr/cndtr/fault_tim1_cnt/fault_tim15_cnt/fault_tim2_cr1` | 清理前DMA和级联定时器状态；依次读取，不是原子总线快照 |
| `fault_opamp_csr/fault_written/fault_progress_age_ms/fault_poll_age_ms` | 故障时OPAMP配置、软件生产位置和进展年龄 |
| `fault_snapshot_valid/fault_observed_ticks/fault_observed_remaining` | valid=1时后两项来自失败路径已接受的计数快照；valid=0不把后两项当成当时的有效观测 |

同一故障的后续IRQ只累计计数，不覆盖最先原因。显式恢复后的下一次故障记录新现场。OPAMP正常读回每毫秒一次，不改变状态机、增益或选择器。

在`s_app`查看：

- `diag_requested_mask/diag_valid_mask`：最近一次诊断的请求/有效通道；CH5=1、CH6=2、CH8=4、VREFINT=8。
- `diag_ch5/ch6/ch8/diag_vrefint`只更新完成且有效的通道；未测/未完成通道保留上次有效值，不再以0覆盖。
- `diag_ch5_ms/diag_ch6_ms/diag_ch8_ms/diag_vrefint_ms`是各通道最近有效帧的发布时间。`diag_ms`是本次发布时刻，`diag_opamp_csr`是诊断结束读回；发布时间相同不等于同步采样。
- `diag_valid_mask=8`时只测到了VREFINT，显示的CH5/6/8可能是较早读数；15表示本次四通道都有有效结果。

## 验证与文件

本地9个测试可执行文件、31条PASS。新增断言覆盖OPAMP寄存器不一致能被观察且不会被自动改写、VREFINT单通道不清零其它通道、诊断部分失败的有效掩码、首个DMA进度不一致现场在清理前保存以及迟到overrun不覆盖原因。原启动、供电、CAN离线、暗场标定、超时/恢复与窗口回归继续通过。

App全部C文件通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；独立目录完整构建无编译警告，Flash/SRAM/DMA门通过：

| 检查 | 结果 |
|---|---|
| text / data / bss | 41,885 / 576 / 21,504字节 |
| Flash装载末址 | 0x0800A5E0 < 0x0801C000 |
| ADC DMA环 | SRAM1 0x20000240，16,384字节NOLOAD |
| SRAM1预留末址/剩余 | 0x20005640 / 27,072字节，已计入链接脚本堆/栈预留 |

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/opamp-evidence-20261230/.build
py -3 tools/check_driver_build.py release/opamp-evidence-20261230/artifacts/Shoot_Detect_CMZY26.elf
```

`Shoot_Detect_CMZY26.hex; artifacts/Shoot_Detect_CMZY26.{bin,elf}`及`SHA256SUMS`；BIN起始地址0x08000000。未改.ioc/生成区，保留用户Ozone配置、CSV、旧release及根build。

以后复测先确认`g_firmware_version="0.1.7-opamp-evidence"`。保持试验条件有记录，取得上述OPAMP和首个故障字段，以及PA3独立实测电压：PA3近3.3V时检查实际闭环，PA3约1.65V而CH8近满量程时检查ADC路径。不能只用初始化句柄或未标有效性的零读数推断电路状态。
