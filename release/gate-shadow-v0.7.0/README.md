# 0.7.0-gate-shadow

在 `feature/photogate-dsp-40`（基线 `develop`/`d21740c`）按研究分支 `Docs/Photogate_DSP_40_Development_Plan.md`
实现的单光门1–40 m/s流式DSP检测SHADOW开发版。**本机未连接/烧写硬件，未做台架验收；P6 ACTIVE候选未发布，
新独立速度数据未采集，默认保持SHADOW且不授予正式速度（速度帧发0xFFFF），不自动写Flash。**

- 固件版本：`0.7.0-gate-shadow`；构建标识：`Jan  2 2027 13:04:59`
- ELF SHA256：`65bc97d355eaa9c2fd1a662c819477dc9d1745dd40b217519818b2eca2ee90f4`
- HEX SHA256：`50bfc395230e7d8096294b9b4c181688526563032911752ef11a8c6099a80217`
- BIN SHA256：`aaa147b8e2b7a1ffa3f3f84982c27f2fb613b9a1114701b8bef6054d147e5c7e`
- 镜像末址 `0x08013860`（<0x0801C000）；DMA环 `0x20000250+16384`；SRAM1预留至 `0x20008820`，余14304 B；
  text 79370/data 592/bss 34256（相对develop基线新增静态RAM约3.97 KiB，<6144 B预算）。
- 内置冻结暂定参数包（研究分支 `gate_profile.bin`）CRC32 `0x76B818A4`，SHA256
  `f01dc942b0263de6…`，`profile_id=1`、算法ID `0x00010001`、FIR ID 1、模板ID 1、光学装配ID 1、
  flags=`PROVISIONAL|SENSITIVE|GUARD`（`speed_authorized=0`）；模板Q14 2×17，门限保护24/16、
  名义24/36，暂定L=15.738269958 mm、δ=46.763986 µs，速度允许宽度域50…160 samples、1–40 m/s。

## 发布文件

| 文件 | 用途 |
|---|---|
| [Shoot_Detect_CMZY26.hex](Shoot_Detect_CMZY26.hex) | 应用区烧录镜像，起始0x08000000（手工烧写，本工作不自动烧板） |
| [artifacts/Shoot_Detect_CMZY26.elf](artifacts/Shoot_Detect_CMZY26.elf) | Ozone符号，含`s_gate`/`s_gatecal`/`s_gate_staging`/`gate_event_history` |
| [artifacts/Shoot_Detect_CMZY26.bin](artifacts/Shoot_Detect_CMZY26.bin) | 二进制镜像，基址0x08000000 |
| [SHA256SUMS](SHA256SUMS) | 发布文件SHA256 |

## 本版内容

- **P1 流式内核** `App/detect/gate_detector.{h,c}`（无HAL，私有状态1632 B）：FIR5严格整数floor、
  W4/W16双窗差、名义/保护门限、watermark迟到峰阻断、同向峰合并/256点长扰动封顶、反向弱峰guard、
  最多3精算任务/8待合并峰有界溢出；局部5点中位电平、10/30/50/70/90%交点、17点Q14模板、内部占比/
  跳变/过渡/不对称/恢复证据门限、CONFIRMED/SUSPECT/MERGED/REJECTED及原因、候选/正式速度资格分离；
  精算经应用历史适配器按≤64点分阶段读取，BUSY重试/EXPIRED失败，不建整段波形缓冲。
- **P2 SHADOW集成**：精确迁入`AdcStream_SetSamplesObserver()`（私有64半字暂存，仅最终
  `ValidateView()==BOARD_OK`交付）；READY后自动SHADOW、64点预热；`s_gate`/`s_gatecal`/16项本地事件
  历史诊断；OFF不关光不停ADC；维护/STOP/故障统一`GateApp_LeaveMeasurement()`停止新事件、清候选、
  取消未发生预约、`ShotReport_AbortPending()`退休epoch；ACTIVE中命令15/16因`measurement_ready=1`
  返回BUSY。首轮具名工程配置`BOARD_ENG_PROFILE_GATE_SHADOW`：共模150 mV、参考跨度15 mV、
  均值底限8码、噪声底限2048 Q8、噪声变化60%（工程配置非模拟规格）。
- **P3 参数/持久化**：`GateProfile` 256 B固定ABI校验与内置只读暂定包；`s_gate_staging` 272 B
  暂存区（写profile/length/revision/crc32后最后写magic `GATS`），命令18/CAN 0x34兼容框架仅在OFF/
  无维护时原子校验应用并重新预热，不自动写Flash；公开0x36只读查询字段且不进入修改缓存。
- **P4 事件/输出/协议**：调试命令17（OFF/SHADOW/ACTIVE）、18（应用暂存包revision）、19（确认空管
  保存GateProfile，不要求τ有效）、20（建立非零epoch，OFF/SHADOW且脉冲/CAN排空）；CAN 0x520/0x521
  v2新增0x34设模式、0x35建epoch、0x36查询，保留0x30…0x33及0x20/0x523…0x527；`PulseOut_SchedulePair`
  事务式双通道预检+分别提交，事件两路分别按各自估计值延迟30 ms（ceil到tick+3000），过期不补发；
  新增速度帧0x528（DLC8大端：seq u16、epoch u32、speed u16；0xFFFF无效/1000…40000合法），在该事件
  五帧之后、下一事件头之前发送；ACTIVE已建epoch内CONFIRMED/SUSPECT/MERGED保留单调序号，SUSPECT/
  MERGED不发帧形成缺口，退休epoch环拒绝复用，无epoch仍允许本地GPIO但CAN不缓存旧事件。暂定参数包
  下正式速度发0xFFFF并计原因，不裁剪/不贴正式标定。
- **P5 Flash schema3**：新负载960 B `GatePackage`（schema3,size,flags + 可选688 B旧光学记录 +
  256 B参数包）；命令16携带光学块+当前参数包，命令19仅要求参数包（τ无效时不带光学块，不伪造）；
  `CalStore_LoadPayload()`按容量/实际长度加载，兼容旧schema1/2只读加载，容量或语义不合格回退另一
  副本且不降低已观察序号；A/B双槽/页/STARTED/COMMITTED/CRC/ECC/NMI规则不变。SAVE恢复后检测保持OFF。

## 本地验证

- `py -3 tools/check_adc_configuration.py`：PASS。
- `py -3 tools/selftest_drivers.py`：**92条PASS**（原有驱动/启动/标定/Flash/协议回归全部通过；
  新增GateProfile校验/暂存原子应用、GateDetector切片不变性/64位索引/BUSY-EXPIRED/断流/长扰动/
  溢出/速度资格、schema3保存回退与140掉电切点、shot速度帧0x528顺序/布局/Abort/退休epoch、
  PulseOut双通道事务、CalControl 0x34-0x36、GateApp全流程SHADOW→OFF→暂存应用→epoch/ACTIVE
  两路预约+速度帧计数→ACTIVE维护门控→命令19无τ保存与恢复保持OFF）。
- 宿主C流式回放（`tools/gate_replay_host.c`+`tools/check_gate_detector_replay.py`，原始数据留在
  研究分支）：敏感/保护与名义24/36两种配置均 pairs62/62、完整形状通过62/62（56 valid每发恰好一次，
  6条标注invalid按未知标签同样通过，2条无候选），56/56 valid_exact_one；名义模式与参考events.csv
  交点最大误差0.00001 sample、宽度最大误差0.000014 sample（要求≤0.1样本/≤1 µs）；切片64/1/7
  逐项一致，failures=0。分类：valid 54 CONFIRMED、2 SUSPECT（慢速配对歧义保留），invalid 5 CONFIRMED/
  1 SUSPECT 按未知标签单列。
- ARM GCC独立构建零警告（`BUILD_DIR=release/gate-shadow-v0.7.0/.build`）；
  `check_driver_build.py` PASS（镜像/DMA/SRAM1边界见上）。未修改`.ioc`、Core生成区、链接脚本、
  旧release、研究分支原始录波与GUI。

## 未完成/待硬件验收（P3/P6）

- 实板动态共模（PA0/PA1/VDDA覆盖全亮/遮挡/恢复）、真实负载下采样无新增错误、GPIO 30 ms时序与
  单事件处理时延<20 ms、DWT分阶段预算/栈高水位、50 Hz与扰动风暴队列压力。
- 新独立14–15 m/s验收（P95≤2%、平均偏差绝对值≤1%、速度可用率≥95%）与1–40 m/s检测矩阵、
  连发/负样本、参考仪位置/不确定度/装配/球批次记录；本版禁止以暂定系数宣称正式测速或默认ACTIVE，
  新数据包通过验收后才授予正式速度资格并另开0.8.0-gate-active候选发布。

详见本工作树 `Docs/Photogate_DSP_40_Implementation_Status.md` 与 `App/README.md`。
