# SampleClock／PulseOut跨段时间原点修复（0.7.4-clock-origin）

本次完成当前工作树D0的基数／代次修正及联合回归，解决探测后或ADC重启后GPIO比较值
使用错误时间原点的问题。保留当前D1/D2接口对齐实现；不改采样率、检测参数、`.ioc`、Core、
链接脚本或主机工程，不自动烧板。

用户已反馈旧版在默认参数下通过自检并可计数、测速及抗干扰；该反馈不等同于已独立验证
GPIO实际输出时间。本次结论来自本机软件模拟与构建，尚待本版实板时序验收。

## 根因和复现

`SampleClock`保留跨段累计的全局tick；探测结束或启动新ADC段时，TIM1/TIM15硬件计数清零。
旧`PulseOut`把全局上升目标的低16位直接写CCR，把全局下降目标的低16位送DMA，
ISR的延迟检查也使用全局目标低16位。累计时间与当前硬件CNT由此使用不同原点。

取新段内`CNT=100`、全局基数`B=2000`为例：

```text
全局当前时刻  G = B + 100 = 2100
全局上升目标  T = G + 3000 = 5100
旧CCR = T mod 65536 = 5100     → 从CNT=100再等5000 tick，即50 ms
新CCR = (T-B) mod 65536 = 3100 → 从CNT=100再等3000 tick，即30 ms
```

从修复前HEAD `ebec0f6`提取原始`sample_clock`、`pulse_out`、`driver_logic`到系统临时目录，
链接真实驱动和硬件shim，复现结果如下；未回滚或覆盖工作树。

| 全局基数B | 新段CNT | 旧上升比较值 | 旧行为 |
|---:|---:|---:|---|
| 0 | 100 | 3100 | 30 ms正常 |
| 2000 | 100 | 5100 | 多等2000 tick，延迟50 ms |
| 100000 | 100 | 37564 | 装载后剩余裕量37464 > 5000，两路均撤销布防 |

因此仅看`s_gate.pulses_scheduled`或CAN的OUTPUT预约位不能证明物理脉冲已经按时发生。

## 驱动不变量

1. `SampleClock_Prepare()`先停钟，在硬件计数清零的同一临界区保存`B=ticks`、
   重置增量游标并递增`generation`；0保留为无效代次。上层使用的全局tick不清零。
2. `SampleClock_CaptureSnapshot()`在同一次快照返回全局ticks、本段base、generation和
   实际读到的TIM1 CNT。`local == (ticks-base) mod 65536`；运行中仍保留级联边界BUSY保护。
   此接口及基数读写仅允许主循环调用。
3. 所有排队目标、超期及冲突检查都使用全局tick；写硬件前统一换算：

   ```text
   上升CCR       = (rise-base) mod 65536
   DMA下降比较值 = (rise+5-base) mod 65536
   ISR延迟       = (CNT-local_rise) mod 65536
   ```

4. 每个脉冲携带预约时的generation。旧代次排队目标不能写入新段CCR；已布防脉冲在
   服务时发现代次变化则撤销。上层停流／维护依旧先清预约，不依赖此兜底代替安全启停。
5. 全局tick是采样时钟累计时间，不包含停钟期间的墙上时间。ADC切段、时钟代次改变后，
   主从时间映射必须按现有协议失效并重新标记／绑定，不能跨停钟直接沿用。

`PulseOut_Schedule/SchedulePair`调用方继续传全局tick，禁止先减base或截成uint16。
协议中的事件和标记目标也继续使用全局Q8 tick，未为修复原点错误而更改线上时间含义。

## 真实驱动联合模拟

`tools/tests/clock_pulse_test.c`链接真实SampleClock、PulseOut和driver_logic。
新增逐tick用例实际推进TIM1/TIM15、比较翻转、DMA写下降值和ISR，再核验边沿；
不会直接把CNT跳到“期望CCR”来替代时间验证。

| 场景 | 本版模拟结果 |
|---|---|
| B=0，新段相对中心时刻预约+3000 tick | 中心30 ms；离开时刻比中心晚1 ms，输出31 ms；各自相对估计延迟30 ms |
| B=2000 | 同上，无额外20 ms |
| B=100000 | 同上，双路布防、上升、下降均完成 |
| B=100000且跨16位CNT回绕 | 同上，下降比较和ISR均使用本段坐标 |
| 完整启动，第2采样段／时钟代次4 | 真实ADC→检测→CAN五帧→双路模拟GPIO全部核验通过 |
| Flash维护恢复，第4采样段／时钟代次8 | 重新建立会话检测后，两路边沿仍对应新段中的全局目标 |
| D2正常时基标记 | 通过CAN 0x43读回目标Q8，核对两路实际模拟上升时刻相同且均与目标对应 |

所有正常脉宽为5 tick／50 µs。完整检测事件的整数目标采用现有ceil规则，
相对亚采样估计的预约延迟为30 ms至不足30.010 ms；这只是模拟时基和取整结果，
不宣称实板绝对光学计时精度。

全应用硬件shim新增GPIO翻转的独立墙上时间记录，并解码实际提交的0x523…0x527五帧。
测试从一次有效时钟快照建立参考，核对线上目标Q8与模拟引脚边沿，避免用同一个CCR值
同时生成实际值和期望值。原有跨代次排队、已布防失效、DMA启动失败、BUSY、丢样、
启动与Flash掉电回归继续保留。

## 验证与发布

- `py -3 -B tools/selftest_drivers.py`：130条PASS，包含14个真实时钟／脉冲场景、
  完整启动／维护恢复的真实PulseOut应用回归及D1/D2通信路径。
- `check_adc_configuration.py`通过；CH5差分、100 kS/s与8192点DMA环不变。
- ARM GCC完整独立构建零警告；六个时钟／脉冲／应用源文件另通过
  `-Wall -Wextra -Werror -fsyntax-only`。
- Flash镜像末址`0x08015110 < 0x0801C000`；DMA环`0x20000250+16384`；
  SRAM1预留末址`0x20008D58`，余12968 B；text/data/bss为85691/592/35592 B。
- 交付位于[clock-origin-v0.7.4](../release/clock-origin-v0.7.4/README.md)，
  HEX置版本根，BIN/ELF置artifacts，其余日志和中间产物留在Git忽略的`.build`。

未烧写、未提交或推送。实板需在正常上电、重复启停、诊断恢复和Flash维护恢复后，
同时测两路GPIO并对照CAN目标；确认`s_pulse.risen/completed`随事件增长，
`arm_late/arm_failed/stale/errors`在正常流程不新增。软件模拟通过不代替这些硬件验收。

此前按用户选择暂缓的约11.93小时检测计数回绕问题不在本次修复范围，仍保留其已知限制。
