# ADC drop 调查：快照竞争被误判为样本失效

## 结论与证据

在旧版消费路径确认并复现了一个软件错误：读取后校验重新取得硬件快照，正常采样边沿导致`BOARD_BUSY`时，布尔接口返回false；消费者随后增加`read_dropped`并推进游标，丢弃实际仍有效的整批样本。修复版本为`0.1.1-adc-read-retry`，不需要修改`.ioc`、DMA映射、优先级或过采样参数。

证据文件：[Ozone Watch导出](../dbgwatch/Ozone_Watched_Data_1_261228.csv)。该文件为24个变量的单次Watch表导出，每项1 Hz刷新，不是有时间轴的连续采样；24个符号地址与用户原`build/Shoot_Detect_CMZY26.elf`全部一致。原CSV及原build产物未改动。

| 观察值 | 含义 |
|---|---|
| state=2、faults/history/config=0、segment=1 | 单段持续采样，未进入故障恢复 |
| trigger_ticks=8,464,415 | 名义100 kS/s下约84.64415秒 |
| samples=8,186,977 | 已成功提交消费的点数 |
| read_dropped=277,415 | 软件主动跳过的点数，约占触发总数3.2774% |
| overrun=0、dma_errors=0、clock_errors=0 | 记录中没有ADC溢出、DMA传输错误或时基连续性错误 |
| window_expired=0 | 原视图获取路径没有报告窗口过期 |
| poll_max=65 µs、slice_max=31 µs、loop_max=68 µs | 不支持把持续drop归因于约81.92 ms历史环被正常调度覆盖 |
| DMA边界通知=2066 | `2066×4096=8,462,336`，与触发数相差2079，处于下一个4096点半环内 |

`trigger_ticks - samples - read_dropped = 23`。数值与丢弃计数解释相容，但各行非原子刷新，不能把23直接当作精确实时积压或漏样量。单次快照也不能证明所有硬件边沿都绝对无误；本次软件问题由下面的定向复现独立确认。

## 错误路径

1. `SampleClock_Capture()`读取TIM1低位、TIM15高位、DMA CNDTR、TIM1低位。
2. 如果两次TIM1低位不同，或低位位于级联保护边界0/65535，返回`BOARD_BUSY`，要求稍后重试。这是正常一致性保护。
3. 旧`AdcStream_ViewStillValid()`内部再次调用`AdcStream_GetSnapshot()`，把所有非OK结果都折叠成false。
4. 旧`AdcStream_Consume()`对false执行`read_dropped += count; consumer += count;`。

因此，无需ADC overrun、DMA错误、时钟缺失或历史覆盖，只要最终校验撞上正常触发，就会发生软件丢弃。此前模拟外设测试只在主循环调用之间推进时间，没有覆盖驱动函数内部的寄存器读取竞争，这是测试遗漏。

## 复现和修复

宿主测试直接编译真实`adc_stream`和`sample_clock`代码，仅在模拟TIM1寄存器访问时注入普通采样边沿，DMA保留一组在途转换。旧代码在“末次快照第二次CNT读取”注入后，断言`read_dropped不变`失败；同时ADC/DMA/clock错误均为0，与板端记录一致。

修复增加`AdcStream_ValidateView()`状态接口：

| 返回 | 消费处理 |
|---|---|
| `BOARD_OK` | 提交统计/计算结果并推进读游标 |
| `BOARD_BUSY` | 只累计重试次数，保留游标和未提交状态，下一圈重读 |
| `BOARD_EXPIRED` | 窗口覆盖或保护裕量不足，可丢弃切片并累计覆盖计数 |
| `BOARD_ERROR/NOT_READY/INVALID` | 不作为正常丢样推进，交由采样段/故障状态处理 |

原布尔查询保留兼容；false仍可能表示忙，禁止新消费者用它决定丢弃。新增可观测量：`s_adc.snapshot_busy`、`s_adc.read_retries`、`s_adc.read_overwritten`、`s_adc.dma_written`、`s_adc.consumer_pos`、`s_adc.backlog_max`。

回归测试轮流在消费前、视图获取、消费后和最终校验四次快照中注入竞争，共128次；要求每次只重试、不丢弃、不提前提交，随后样本恰好消费一次。另让生产速率长期高于每圈64点消费预算，要求真实历史覆盖仍报告`read_overwritten/read_dropped`，避免通过关闭校验掩盖问题。原有整圈缺失、边界停钟、诊断恢复、脉冲、DAC/PWM和CAN测试继续执行。

## 上板复测

结构整理后的当前新镜像版本为`0.1.2-grouped-metrics`，尚未烧写。重测时同时确认该版本与匹配ELF，观察至少90秒：

- 允许`s_adc.snapshot_busy`和`s_adc.read_retries`增长。
- 正常负载下`read_dropped=0`、`read_overwritten=0`、overrun/DMA/clock错误为0，segment保持不变。
- 积压峰值应远低于8160点；记录相同Ozone刷新设置下的poll/loop峰值。
- 原记录CH8全为4095，属于另一个模拟量程问题。没有脱离满量程前，RMS=0不能用于评价降噪效果。

本次保持ADC DMA2_CH3、100 k输出/s、4x过采样右移2及所有硬件生成配置不变。

## 后续澄清：DMApending每秒数十次是否为丢样

`s_adc.dma_pending`仅在半满和全满回调各加1，没有消费递减逻辑，也不参与采样连续性判定。名称是历史命名，含义为累计DMA边界事件。8192点环、100 k输出/s下，两个回调各约12.207次/秒，交替每40.96 ms发生一次，合计约24.414次/秒。这种增长正常。

原快照2066次通知对应名义采样时间约84.6秒，符合该数量级。4x内部转换只发布一次平均值，DMA每10 µs搬一个半字，吞吐200,000字节/秒。仅凭通知增长无法判断DMA是否丢样或总线是否来不及搬运；最新版本是否仍实际丢样，需要新的`read_dropped/read_overwritten`、overrun、DMA/clock错误、积压峰值及版本信息。

0.1.2把同模块调试量集中为`volatile adc_stream_metrics_t s_adc`，字段用`s_adc.read_dropped`等结构成员访问；其他模块对应`s_pulse`、`s_can`、`s_analog`、`s_emitter`与`s_app`。静态运行状态分别聚合在具名模块私有结构内，不作为Ozone公共接口。原用户CSV与旧build是0.1.1的证据，不可与0.1.2符号地址混用。
