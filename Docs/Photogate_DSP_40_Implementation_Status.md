# 单光门1–40 m/s DSP 生产实现状态（0.7.3-gate-shadow）

依据研究分支 `develop_recording-1` 的 `Docs/Photogate_DSP_40_Development_Plan.md` 在
`feature/photogate-dsp-40` 实施。本文件只记录生产实现与离线证据；**未连接/烧写硬件，未做台架
验收，未合并/推送分支**。原始录波、GUI、录制固件和研究脚本留在研究分支，不进入本生产工作树。

## 本次审查修复

0.7.3处理用户选定的审查项1/2/3/4/6/7/8，修复模式/epoch候选归属、溢出会话不确定性、采样故障退出、BUSY预约重试、有符号缩放、参数校验及Q16比值。见[完整修复及验证](Photogate_DSP_40_Review_Fixes.md)。第5项计数回绕明确保留，未作实现修改。

本版ARM完整构建零警告，镜像末址0x08014190，SRAM1余14088 B；107条宿主PASS（含14个新增应用场景）、移位检查和64包三种切片回放通过。下面P0…P6保留原阶段记录，当前资源和修复后行为以上述说明及0.7.3发布说明为准；未作本次实板验收。

## P0 冻结与参数包（研究分支产物）

- 输入64包哈希清单 `Docs/Analysis/Waveform_20270101/INPUT_SHA256SUMS`（128项）保持不变；
  `tools/build_gate_profile.py` 只在研究分支运行，记录 replay/analysis/builder 脚本 SHA256，
  生成：
  - `Docs/Analysis/GateDSP_40/GateProfile.json`（模板/标定/域/门限/冻结哈希）
  - `Docs/Analysis/GateDSP_40/gate_profile.bin`（256 B固定ABI，CRC32 `0x76B818A4`，
    SHA256 `f01dc942b0263de6…`）
  - `Docs/Analysis/GateDSP_40/frozen_spec.json`
- 固定模板 `template_q14`（2×17, 40条7cad valid中位数），FIR5 `[13,30,42,30,13]/128`，
  保护门限 W4/W16 = 24/16，名义门限 24/36，算法ID `0x00010001`，FIR ID 1，模板ID 1，
  光学装配ID 1，profile_id 1。
- 暂定速度包：`L=15.738269958 mm`（Q16 um）、`delta=46.763986 µs`（Q16 samples），
  `flags=PROVISIONAL|SENSITIVE|GUARD`（`speed_authorized=0`）；允许宽度域
  50…160 samples（训练 ≥12 m/s 实测61.24…128.32 samples，加裕量）；速度域 1000…40000 mm/s。
  16发重复会话（未参与拟合）相对读数 P95≈1.484%，仅作暂定探索包证据，**不是新独立验收**。
- 生产只接收冻结参数包字节：`App/detect/gate_profile_default.c` 为自动生成的只读内置缺省，
  生产不重新计算模板/拟合；后续通过暂存区+命令18或Flash schema3更新。

## P1 可移植流式内核（已实现并宿主验证）

- `App/detect/gate_profile.{h,c}`：256 B ABI静态断言、CRC/ID/范围校验；`gate_package.{h,c}`：
  schema3 960 B包校验；`gate_profile_store.{h,c}`：运行参数+272 B暂存区、原子校验应用
  （magic/length/revision/crc/profile）与来源/代次。
- `App/detect/gate_detector.{h,c}`（无HAL，私有状态1632 B）：
  FIR5负值严格floor、W4/W16双窗差整数放大比较、watermark阻断迟到W16峰、同向峰合并
  （≤16点合并保留较大者，更长间隔标歧义）、反向弱峰guard、连续越限256点封顶记长扰动、
  最多3精算任务/8待合并峰且有界overflow计数；局部5点中位电平、10/30/50/70/90%交点、
  17点Q14模板、内部占比/跳变/过渡/不对称/恢复证据Q格式门限；CONFIRMED/SUSPECT/MERGED/
  REJECTED及稳定原因；速度候选/正式资格分开；历史读取适配器块≤64点，BUSY等待、EXPIRED失败。
- 宿主C流式回放 `tools/gate_replay_host.c` + `tools/check_gate_detector_replay.py`（原始数据
  不在生产版本库，验证时指向研究数据）：
  - 敏感/保护模式与名义24/36模式均 pairs 62/62、完整形状通过 62/62（56 valid 每发恰好一次，
    6条标注invalid按未知标签同样通过，2条无候选），56/56 valid_exact_one；
  - 名义模式与参考 `events.csv` 交点误差 max|in|=0.00001 sample、max|out|=0.00001 sample、
    最大宽度误差 0.000014 sample（远优于≤0.1样本/≤1 µs要求）；
  - 切片大小 64/1/7 结果逐项一致；输出0失败；
  - 分类统计：valid 54 CONFIRMED、2 SUSPECT（慢速同向峰间隔>16点的配对歧义，未强行提高确认率），
    invalid 5 CONFIRMED/1 SUSPECT（参考同样通过，作为未知标签单列）。
- `tools/tests/gate_detector_test.c` 覆盖1/7/64/整块/随机切片一致、64位大索引、
  历史BUSY/EXPIRED、断流/换段重预热、256点长扰动、候选溢出、固定极值/短尖峰、
  名义/授权速度包与宽度超域、暂定速度0xFFFF资格。

## P2 SHADOW集成（已实现，缺真实板验证）

- `AdcStream_SetSamplesObserver()` 精确迁入：仅注册时在DMA遍历内暂存64半字，最终
  `ValidateView()==BOARD_OK`才同步交付，BUSY/EXPIRED语义与原子摘要一致；`App_Samples`
  是唯一分发点。
- READY后自动进入默认SHADOW（`GATE_VERSION_DEFAULT_MODE=GATE_MODE_SHADOW`）；64滤波点预热后
  `detector_ready=1`，但`measurement_ready`仅在ACTIVE且预热/输出就绪为1。
- SHADOW完整运行流式检测/精算/分类/本地16项事件历史，不预约GPIO、不发布CAN时间戳/速度帧。
- OFF不关光不停ADC；维护入口/STOP/故障/取消统一`GateApp_LeaveMeasurement()`：
  停止新事件、清未完成候选/任务、取消未发生两路预约、`ShotReport_AbortPending()`退休epoch；
  ACTIVE中命令15/16因`measurement_ready=1`返回BUSY；SHADOW中改参数包返回BUSY。
- 观测：`s_gate`、`s_gatecal`、`gate_event_history[16]`、`s_gate_staging`（见App/README）。
- 静态工程配置迁移为首轮具名配置 `BOARD_ENG_PROFILE_GATE_SHADOW=1`：
  `BOARD_ADC_COMMON_MODE_MV=150`（原180），`reference_span=15`、`mean_floor=8`、
  `noise_floor_q8=2048`、`noise_spread=60%`；均单独在README登记，不宣称为硬件规格。

## P3 参数/CAN/持久化（软件已实现，新独立验收数据待采集）

- 暂存区由调试器写入 `s_gate_staging.profile/length/revision/crc32`，最后写 `magic=GATS`；
  命令18/CAN 0x34-0x36同框架，仅OFF/无维护时校验并原子应用；不自动写Flash。
- 速度正式资格仅由已验收参数包`SPEED_AUTHORIZED && !PROVISIONAL`授予；暂定包在RAM/SHADOW显示
  候选速度，ACTIVE发0xFFFF无效速度并保留原因。未验收/超域/结果越界不裁剪、不贴正式速度。
- 新独立数据采集矩阵（14/14.5/15 m/s×100发独立验收、两端检测、50Hz连发、3h负样本、
  参考仪位置/不确定度/装配/球批次字段）**尚未完成**；待研究分支采集后重跑标定工具生成
  schema包，再走暂存导入验收。

## P4 事件、输出与协议（软件已实现，台架待验证）

- `PulseOut_SchedulePair(exit,center,&mask)`：同临界区队列副本预检+分别提交；bit0离开、
  bit1中心；一路失败不误伤另一路；事件目标=ceil(估计Q8/256)+3000 tick，两路分别相对
  中心/离开估计延迟30 ms；失败/过期清对应OUTPUT标志，不补发。
- `GateApp`：独立candidate/confirmed/suspect/merged/rejected计数；ACTIVE已建立epoch内为
  CONFIRMED及潜在通过（SUSPECT/MERGED）保留单调u16序号，SUSPECT/MERGED不发帧形成缺口；
  新epoch从1，旧epoch进入退休环不得复用；无epoch仍允许本地GPIO但CAN不缓存旧事件。
- 新增共享速度帧0x528（不占0x522）：DLC8大端，seq u16、epoch u32、speed u16；
  0xFFFF无效，合法1000…40000 mm/s；仅正式确认事件，紧随其五帧排空之后、下一事件头之前发送；
  缺失不使既有五帧失效（`ShotReport_PublishSpeed`/`ShotSpeed_*`/`ShotReport_AbortPending`）。
- CAN 0x520/0x521 v2新增0x34设模式、0x35建epoch、0x36查询字段（查询不进入修改缓存）；
  保留0x30…0x33与0x20探测/0x523…0x527布局。调试命令1…16保持，新增17(模式)/18(应用暂存包)/
  19(空管保存参数包)/20(建立epoch)。
- 测试：`gate_shot_output_test.c`验证17帧严格顺序[5帧+0x528]×2+无速度事件5帧、大端内容、
  0xFFFF、编解码边界、Abort与退休epoch环；`pulse_hardware_test.c`验证双通道事务/单路失败/
  冲突不回滚其它预约；`cal_control_test.c`验证0x34…0x36及0x36不缓存；`gate_app_test.c`
  全应用验证SHADOW无输出、OFF不关光不停ADC、暂存应用、epoch/ACTIVE 30ms两路目标差38..90tick、
  暂定速度0xFFFF计数、ACTIVE就绪阻断命令15/16、命令19无τ保存与恢复保持OFF。

## P5 Flash与整体回归（软件已实现并本地验证）

- `gate_package_t` schema3 960 B（schema/size/flags/reserved + 可选688 B旧光学记录 + 256 B参数包）。
  命令16携带当前有效光学块+当前有效参数包；命令19只要求参数包，τ无效时flags不带光学块。
- `CalStore_LoadPayload(payload,capacity,&length,accept)`按容量/实际记录长度读取并按schema语义
  接受，支持旧688 B schema1/2只读兼容、容量不足或语义不合格回退另一副本；回退不降低已观察
  序号（修复旧实现回退可能降低sequence的问题）。双槽/页/STARTED/COMMITTED/CRC/NMI不变。
- 测试：`gate_store_test.c`覆盖schema3保存/加载、旧688回退、容量回退、语义坏包回退、
  140个各阶段掉电切点旧/新副本必有一个完整可读；`highpass_startup_test.c` save/boot_load/
  boot_load_legacy通过；`gate_app_test.c`命令19保存profile-only package并完整重启后检测保持OFF。
- 回归结果（本地）：`check_adc_configuration.py` PASS；`selftest_drivers.py` **92条PASS**
  （含新增GateProfile/GateDetector/schema3掉电/shot时序与速度帧/GateApp全应用）；ARM GCC构建
  零警告；`check_driver_build.py` 通过（image end 0x08013860，DMA 0x20000250+16384，
  SRAM1预留至0x20008820，余14304 B）；静态RAM增加3968 B BSS+8 B data，总新增<6144 B
  预算；Flash text 63130→79370 B（+16240 B）仍在112 KiB应用区。

## P6 ACTIVE候选（未交付，必须实板验收后）

尚未完成/未声称：
1. 实板动态共模（PA0/PA1/VDDA覆盖全亮、遮挡、恢复）与过球动态模拟证；150 mV开机门限不是
   ADC物理规格保证；
2. 新独立14–15 m/s验收（P95≤2%、|平均偏差|≤1%、速度可用率≥95%）与1–40 m/s检测矩阵、
   50 Hz连发、3h负样本、参考仪位置/不确定度/球批次记录；
3. 真实台架GPIO时序/30 ms延迟/单事件处理<20 ms、栈高水位、DWT分阶段耗时、50 Hz/扰动风暴
   队列压力、真实CAN 0x528/主控联调；
4. 因此本版默认SHADOW、无正式速度授权；`0.8.0-gate-active`及默认ACTIVE发布未生成。
