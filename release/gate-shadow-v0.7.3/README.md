# 0.7.3-gate-shadow

本版修复用户选定的代码审查项1、2、3、4、6、7、8。默认SHADOW，正式速度授权仍为0。

## 修复与使用变化

- 模式/新epoch清旧候选，以硬件触发位置隔离此前已触发、在途及消费积压样本，重新预热。
- 峰、精算任务及待预约队列溢出，或采样错误/缺口，统一退休epoch、取消预约并保持OFF；排除原因后显式启用并建立新会话。
- GPIO预约仅对mask=0的BUSY有界重试，每圈一次、每事件最多8次。3项固定队列，过期不补发；单路成功不整对重试。CAN在预约终局后发送对应OUTPUT标志。
- 修复负数左移和Q16比值提前饱和，补齐参数单位/范围/交叉关系校验；参数ABI及Flash schema保持原格式。
- 新会话快照BUSY返回BUSY且不退休旧epoch。建epoch后先等detector_ready，再切ACTIVE；切换受理后等待measurement_ready。

完整说明与恢复步骤：[审查修复](../../Docs/Photogate_DSP_40_Review_Fixes.md)。

## 验证

- 完整宿主回归107条PASS，含14个新增应用场景、24个参数坏包拒绝案例和真实内核移位trap检查；覆盖既有Flash掉电回归。
- 研究数据64包，敏感/名义模式、1/7/64点切片一致；各62/62匹配及形状通过，56/56有效录波恰好一次，最大宽度误差0.000014样本，失败0。
- ARM完整构建零警告；额外-Wall -Wextra -Werror检查通过。
- image end=0x08014190 < 0x0801C000；ADC DMA=0x20000250+16384；SRAM1预留末址0x200088F8，余14088 B；text/data/bss=81722/592/34472 B。
- 基于工作树HEAD `d21740c09759454580926c3dc0333790ee7bb0e7`，含未提交及新增源码；关键源码清单见SOURCE_SHA256SUMS。

## 文件

- [HEX](Shoot_Detect_CMZY26.hex)
- [ELF](artifacts/Shoot_Detect_CMZY26.elf) / [BIN](artifacts/Shoot_Detect_CMZY26.bin)
- [发布校验](SHA256SUMS) / [关键源码校验](SOURCE_SHA256SUMS)

所有MAP/O/D/LST和本地验证日志位于被忽略的.build/。Ozone入口随发布对齐到本版ELF。

**已知限制：按用户选择，审查项5约11.93小时连续运行计数回绕未修复。** 本次未烧写或进行实板时序、最坏吞吐、CAN压力及长时间运行验收；离线录波回放不能替代这些验收。
