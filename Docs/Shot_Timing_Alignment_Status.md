# 通信与时钟同步对齐状态（D0/D1/D2）

2027-01-02 · 对应 [检测板后续开发计划](Shot_Timing_Detector_Plan.md)。本版把检测板的时钟/预约（D0）、v2事件与会话通信（D1）以及常亮正常时基按需标记（D2）与计划对齐。**未连接或烧写硬件，未做台架/示波器验收，未改云台工程或`.ioc`，下列为D0/D1/D2阶段当时的构建记录。** D3（PA8改向/停流恢复）与D4（TIM1高速窗）保留为后续可选工作。

## 最新原点修复交付

`0.7.4-clock-origin`已用真实SampleClock/PulseOut逐tick验证探测后重启、完整启动第2段和Flash恢复第4段的输出时刻，核对CAN/D2返回的全局目标与模拟GPIO边沿；130条宿主PASS，ARM零警告。独立release镜像及本次边界见[时钟原点修复](Clock_Pulse_Time_Origin_Fix.md)，本次未修改主机、未烧板。后面的126条PASS等为此前阶段记录，不替代新版本交付数据。

## D0 时钟与跨段预约

- `SampleClock_Prepare()`在硬件清零时原子保存本段全局基数 `B=ticks` 并递增 `generation`（0保留无效）。`SampleClock_CaptureSnapshot()`返回 `{ticks, base, generation, local=(ticks-base) mod 65536}`；`SampleClock_Capture()`保持原签名。全局tick跨段保留。
- `DriverLogic_QueuePush/Pop` 队列条目携带预约时的采样时钟代次，排序/冲突/过期仍按全局tick。`PulseOut_Schedule/SchedulePair`在预约时记录代次；`PulseOut_Arm`校验代次、全局提前量(3..5000 tick)和装载后段内剩余裕量，上升CCR写入`(rise-B) mod 65536`，DMA下降比较值写入`(fall-B) mod 65536`；`PulseOut_OnCompare`的ISR延迟检查改用`local_rise`。`PulseOut_Service`发现已布防脉冲属于旧代次或超期/DMA异常时撤销并计数，旧代次排队事件弹出时拒绝，绝不写入新段CCR。
- `s_pulse`新增 `arm_failed`、`arm_late`、`dma_errors`、`stale`；`completed`仍只证明比较完成与下降DMA装载，CAN OUTPUT位只证明预约，不能作为实际边沿证据。
- 验证：新增 `tools/tests/clock_pulse_test.c` 链接真实`SampleClock+PulseOut+driver_logic+mock HAL`，覆盖计划用例（10 ms/CNT=1000、20 ms/CNT=2000探测→重新Prepare→CNT=100→`ticks=2100`→预约中心5100→CCR2=3100/下降比较3105/CC2布防）、基数0/2000/4001/65536/100000、段内16位回绕、切段时排队与已布防事件、DMA启动失败；`pulse_hardware_test.c`保留双通道事务/冲突/延迟测试。
- `native gate_app_test`现在有两种构建：原`mock_runtime.c`注入桩用于既有BUSY/部分成功/过期场景；`-DMOCK_REAL_PULSE_OUT`链接真实`pulse_out.c`，仅模拟DMA与定时器比较/外设。真实路径验证启动探测第一段→ADC采样第二段（基数2000）、双路预约/布防/实际比较完成、SAVE停流恢复后的新段（新基数/新代次）再检测脉冲完成。

## D1 v2事件与会话

- `GateApp_RequestMode(ACTIVE)` 要求 `s_gate.epoch != 0 && s_shot_report.epoch == s_gate.epoch`；`GateApp_Service`在ACTIVE期间发现epoch不一致/零会以资格故障退出OFF；`GateApp_PublishOutput`在头帧epoch不同于本地/上报层时拒绝发布并计入`publish_failed`。无会话的ACTIVE本地GPIO路径已移除。
- 旧 `0x520/0x20` 探测不再直接调用`ShotReport_BeginEpoch`。`ShotReport_SetEpochRequester()`由main_app注入`App_ProbeEpoch`：要求检测OFF且无活动检测，再经`App_GateEpochSet→GateApp_SetEpoch`建立会话；无hook/拒绝hook时不产生脉冲也不改epoch。原探测条件（READY/RAW、非校准活动、非测量就绪、光源关闭、队列与脉冲空闲）保留。
- `ShotReport_Service` 单事件100 ms总截止改为从首次服务该事件开始计时，覆盖TX忙等待、五帧编码/发送、排空等待和速度帧发送各分支；超时清理当前事件与速度帧状态并计入`aborted`。`ShotReport_AbortPending`同时清理`active/started_ms`。
- 维护停流阶段（`App_StoreService`）用同一总截止（自`store_started_ms`100 ms）覆盖ADC停转、应用队列、CanRaw软件队列和三硬件邮箱：先`ShotReport_AbortPending()`+`CanRaw_MaintenanceAbort()`（清TX队列并请求中止在途邮箱），等待`ShotReport_IsIdle() && CanRaw_TxIdle()`，超时以`APP_FAULT_STORE reason=4`失败；随后才`CanRaw_MaintenanceBoundary()`丢弃陈旧RX/核对状态并开始Flash请求。
- 固定测试向量：`gate_shot_output_test.c`校验0x523…0x527五帧与0x528速度帧大端字节；`gate_event_policy.h`（无HAL策略）与测试校验CONFIRMED占号发帧、SUSPECT/MERGED占号无正式帧形成缺口、REJECTED不占号及u16序号回绕；`shot_report_test.c`校验探测不得绕过、TX持续忙和排空不结束时总截止、重复命令与旧epoch；`can_hardware_test.c`校验维护中止清软件队列/硬件邮箱并恢复`CanRaw_TxIdle`。
- `gate_comm_test.c`通过真实`CanRaw`+`CalControl`回调走完整应用：默认SHADOW、无epoch拒绝ACTIVE、`0x34` OFF/重复幂等、`0x35`建非零epoch、`0x36`查`0x001/0x002`、`0x34` ACTIVE后`0x36(0x005)=1`、ACTIVE中晚到epoch请求BUSY、OFF退休旧epoch不可复用、`s_gate.epoch==s_shot_report.epoch`。

## D2 正常时基按需标记协议

控制入口沿用`0x520`请求/`0x521`应答、版本2、大端8字节封装：`byte0=2, byte1=opcode, byte2-3=seq, byte4-7=argument`；应答`byte0-1=seq, byte2=opcode, byte3=结果码(0 OK/3 INVALID/4 BUSY/5 NOT_READY/6 EXPIRED/7 CONFLICT), byte4-7=value`。查询类opcode不进入状态修改去重缓存；其余同seq同op同参数重复请求返回缓存应答，不同参数报冲突。

| opcode | 名称 | argument | 成功value / 语义 |
|---|---|---|---|
| `0x40` | CAPABILITY | 0 | 能力位：bit0正常时基标记、bit1双线PA9+PA8、bit2多帧结果快照、bit3 epoch绑定；当前`0x0F` |
| `0x41` | PREPARE | task_id(非0) | 返回来源segment。要求READY常亮连续采样、检测OFF、`gate_epoch==report_epoch==0`、无检测占用/待处理任务/待预约输出、PulseOut/ShotReport/CanRaw空闲、无Flash/诊断/光学校准活动、供电/时钟合格。快照task_id、segment、config_generation、clock_generation、ADC错误基线、供电/时钟/常亮资格。同task_id进行中重复请求幂等；不同task_id进行中BUSY |
| `0x42` | ARM | `point[7:0] | lead_ticks[23:8] | channel_mask[31:24]` | 返回结局枚举。point 0..15拟合点、16独立验证点；lead 3..5000 tick；mask bit0离开PA8/bit1中心PA9，必须含中心位，允许`2`(单线中心)或`3`(双线)。同一时刻只允许一组在途标记：PulseOut未空闲返回BUSY且不记录结果。目标`target_tick=now_tick+lead`，`target_q8=target_tick<<8`，按已知整数tick预约；双线用事务式`SchedulePair`。重复同点同参数返回原结局且不重发；同点不同参数CONFLICT |
| `0x43` | READ | `point[15:8] | field[7:0]` | 查询类；多帧读取同一任务/点的不可变快照，不把多个时刻硬塞进一帧 |
| `0x44` | CANCEL | task_id | 作废当前任务、取消在途脉冲并记录原因CANCELLED；重复取消幂等；绑定后取消CONFLICT |
| `0x45` | BIND | epoch(非0) | 仅在切SHADOW后的AWAIT_BIND状态、`gate_epoch==report_epoch==epoch`、segment/config/clock/ADC错误/资格/常亮未变、脉冲空闲时将暂存映射绑定该epoch；条件变化作废并EXPIRED |

`0x43` 字段：任务级 `0x00 task_id`、`0x01 source_segment`、`0x02 config_generation`、`0x03 clock_generation`、`0x04 state`(0 IDLE/1 PREPARED/2 AWAIT_BIND/3 BOUND/4 INVALIDATED)、`0x05 bound_epoch`、`0x06 start_epoch`、`0x07 point_count`、`0x08 invalid_reason`(0 none/1 cancelled/2 condition/3 session/4 timeout/5 gate leave)、`0x09 qualification`(bit0供电/bit1时钟/bit2常亮)；点级 `0x10 marker_seq`、`0x11 target_q8[31:0]`、`0x12 target_q8[63:32]`、`0x13 request_mask`、`0x14 scheduled_mask`、`0x15 outcome`(0 none/1 scheduled/2 partial/3 expired/4 conflict/5 busy/6 failed/7 invalidated)、`0x16 target_tick低32位`、`0x17 schedule_result(board_result_t)`、`0x18 arm_argument`。任务字段可随时读取；点字段需该点已有结果。启动时任务不存在，仅`state`可读为0。

隔离与失效规则：

- 标记不调用`ShotReport_Publish`、不进入0x523…0x527/0x528队列、不占用正式事件序号，也不发0x523头帧；0x521应答是独立维护报文，避免`calibration_active`拒收和正式帧重组状态混用。标记全程保持常亮与连续采样，`GateApp`保持OFF；标记结束后仍保持OFF，由主机显式切SHADOW。
- 标记进行中（PREPARED/AWAIT_BIND）禁止并行Flash保存（命令16/19）、诊断、手动τ、`0x35`建会话（PREPARED阶段）以及模式切换：ACTIVE始终BUSY；OFF→SHADOW仅在无在途脉冲（PulseOut空闲）时允许，成功后进入AWAIT_BIND；在途脉冲未完成时SHADOW请求BUSY。`0x35`在AWAIT_BIND阶段允许以建立新epoch，`0x45`再核对绑定。
- 任一条件变化（供电/时钟/常亮/资格、ADC错误计数、segment、config_generation、clock_generation、进入Flash/诊断/光学校准）、离开检测/故障、取消、5 s任务超时（PREPARED/AWAIT_BIND）都会作废当前标记并取消未完成脉冲；BOUND后若会话epoch/上报epoch变化、离开检测或上述条件变化也作废。主机等待`0x36(0x002)=1`（SHADOW启动与0x35新epoch重启检测后的两次预热完成）再开放统计。无自动周期脉冲。

主机正常顺序（与[云台计划](Shot_Timing_Host_Plan.md)对齐）：禁发并确认无在途请求→`0x34(0)` OFF→`0x40`能力→`0x41(task_id)`准备并读回`source_segment/config/clock/qualification`→主机布防捕获后按约20 ms间隔（首轮留裕量）逐点`0x42`(0..15拟合，16验证)，每点读`0x43`目标Q8/掩码/结局，忙则用新序号推迟重试→`0x44`或结束后保持OFF→主机拟合/验证→`0x34(1)` SHADOW→`0x35(epoch)`并读回`0x001/0x036`等→等`0x36(0x002)=1`→`0x45(epoch)`确认绑定并读回`0x04=3/0x05=epoch`及代次未变→`0x34(2)` ACTIVE等待`0x36(0x005)=1`。

## 验证与剩余项

本地结果（独立构建目录 `build/alignment-d0d1d2`，未提交/未发布）：

- `py -3 tools/selftest_drivers.py`：**126条PASS**（原107条回归全部保留，新增clock_pulse 10场景、真实PulseOut gate_app 8场景、gate_comm 1场景）。
- `py -3 tools/check_adc_configuration.py`：PASS。
- ARM GCC完整构建零警告；`check_driver_build.py`：镜像末址 `0x080150F8`（<`0x0801C000`），DMA缓冲 `0x20000250+16384`，SRAM1预留至 `0x20008D58`，余 **12968 B**；`text=85666, data=592, bss=35592`。
- 未验证/未变更：真实GPIO时序/示波器、CAN总线负载与主机联调、云台工程H0..H5、D3/D4硬件改线与高速窗、`TIM1_80MHz`双向标定、release打包/版本号；`0x20`旧探测仍保留用于旧模式但不得绕过GateApp换代。

## 云台侧对齐（H0–H3 首版，2027-01-03）

在 `ODW_Gimbal`（`feat/Gooseneck` + 未提交工作区）落地主机侧首版；只读观测为默认，
未接 GPIO、未烧写、未做台架/示波器验收，未修改 `.ioc`。

- **共享库**：`ODW_Gimbal/Common/shot_timing.c/.h` 与检测板 `Common/` 完全一致（已同步
  本目录 `Common/`），新增 `Common/shot_control.h`（0x520/0x521 v2 会话 + D2 标记
  0x40..0x45/字段/结局常量）。云台 `CMakeLists.txt` 通过 `ODW_SHOT_COMMON_DIR`
  显式引入并在 configure 阶段校验契约（`SHOT_WIRE_VERSION=2`、`SHOT_SPEED_FRAME_ID 0x528U`、
  `ShotRecorder_SetEpoch`），拒绝静默使用录波分支旧副本。`tools/test_shot_host.py`
  与 CMake 共用该路径并做同样的拒绝。
- **H2 记录器修复**（`Common/shot_timing.c`，检测板 selftest 126 条仍通过）：请求拆为
  `WAITING/CLAIMED/IDLE`；匹配窗关闭并处理完窗内全部边沿后才提交；同窗两沿判
  AMBIGUOUS；`CancelRequest` 覆盖已认领待校验（标 `SHOT_LOG_CANCELLED`，迟到沿不复活）；
  显式 `ShotRecorder_SetEpoch`（清匹配/边沿/序号基线、取消未决请求、保留历史；绑定后
  其它 epoch 按 `stale_events` 拒绝，新会话首条事件不重置映射；首条非 1 序号使待判首发失效）；
  `ShotRecorder_Speed` 单独关联 0x528（缺失/0xFFFF 仅速度无效）。可行性表 5 组边界用例
  已成为 `ODW_Gimbal/tests/shot_timing_test.c` 回归。
- **主机服务** `Application/shot_host.c/.h`：整数 DWT 扩展到 64 位纳秒（>20 s 服务间隔、
  DWT 禁用或 168 MHz 频率改变撤销映射）；有界输入/接收队列（ISR 只拷贝帧与本机时间，
  仅 0x521/0x523..0x528 入队）；v2 五帧重组存档；0x528 速度关联；0x521 按 seq+opcode
  匹配；0x520 控制客户端：普通会话（0x36/0x32 查询 → 0x34(1) SHADOW → 0x35 新 epoch →
  回读 → 等待 0x36(0x002)=1 → 0x34(2) ACTIVE → 等待 0x36(0x005)=1 → RUNNING 周期复核）
  与 `captures_enabled=1` 时的 **D2 标记流程**（要求无发射许可/在途请求：0x34(0) OFF →
  0x40 能力 0x0F → 0x41 准备 + 0x43 回读 source_segment/config/clock/qualification/state/task →
  17 个点按 25 ms 间隔 `0x42` ARM(lead=500 tick，双线 mask=3) → 每点 `0x43` 读 target_q8/
  scheduled_mask/outcome，唯一双沿且双线差 ≤20 µs → 16 点 `ShotClock_AddAnchor` 拟合，
  第 17 点独立验证残差 ≤20 µs → `0x34(1)` SHADOW → `0x35` epoch + 回读 → 等待 0x36(0x002)=1 →
  `0x45` 绑定 + `0x43` 回读 state=3/bound_epoch/代次 → 把暂存映射绑定到已显式切换的会话 →
  `0x34(2)` ACTIVE 等待 0x36(0x005)=1）。失败/超时/切段/退出/掉电撤销资格并报告原因；
  旧版无 0x40 会退回无映射普通会话，无 0x36 控制回复则退化为只读 v2 采集。标记期间出现
  业务请求时标记作废但保留该请求等待。错误统计覆盖 RX/输入溢出、FOV0、Bus-Off、冲突
  片段、跨 epoch 残片、序号缺口；保留显式 `0x520/0x20` 探测（不自动周期发送）。
- **接入**：`Bsp/bsp_CAN.c` FIFO0 回调先校验 HAL 返回/标准数据帧/DLC=8，再对 CAN2 调用
  `ShotHost_CanRxFromISR`（与 `ROBOT_ID` 无关），既有电机/遥控/底盘分发不变；
  `Src/main.c` 在 `DWT_Init(168)` 后、`CAN_Device_Init()` 前 `ShotHost_Init()`；
  `Src/freertos.c` 复用 ChassisTask 每 1 ms 调 `ShotHost_Service()`（`osDelay(1)`），
  并用 `uxTaskGetStackHighWaterMark(NULL)` 写 `s_shot_host.stack_high_water_words`；
  `Application/shoot_task.c` 在 `Shoot_Set_Mode` 后记录只读“许可”计数、`Shoot_Get_CtrlValue`
  后以最终“已接受”边沿调用 `ShotHost_RequestLevel`（旧 `CalculateShootDelay`/`shoot_delay`
  保留对照）。`captures_enabled` 默认 0：无 GPIO 时有效延迟数保持 0；主动会话暂由业务/
  调试显式调用 `ShotHost_SessionStart`，固件默认仍是只读存档。
- **验证**（本机，无硬件）：
  - `py -3 ODW_Gimbal/tools/test_shot_host.py`：共享库 11 组 + 主机 11 组全部 PASS（含
    50 ms 首发、无 GPIO=0、重放/重复/缺口/超时/冲突、0x528、会话正反例、显式探测、
    错误/时钟撤销、DWT 跨 32 位回绕、完整 D2 17 点标记+验证+绑定+50 ms 测量）。
  - 云台 CMake/Ninja Release（`build/shot-host-plan`）零新增告警（仅既有 RWX/FreeRTOS
    array-bounds 告警）；ELF 含 `ShotHost_*`/`ShotRecorder_*`/`ShotClock_*`/`ShotWire_*`/
    `ShotSpeed_*`/`s_shot_archive`(17,088 B)/`s_shot_host`(288 B)；RAM 86,072/131,072 B，
    FLASH 111,712 B；`-fstack-usage`：`ShotHost_Service` 152 B、`ShotRecorder_Service`
    192 B（ChassisTask 原栈 256 词，运行时高水位待上板读取）。
  - `py -3 tools/selftest_drivers.py`（本目录）：126 条 PASS（共享库镜像后无回归）；
    `py -3 tools/check_ioc_alignment.py`：168 条 PASS（云台路径由 `ODW_GIMBAL_DIR`/
    相邻目录解析，CMake 源与调用点断言替代旧 Makefile 检查）。
- **仍未做/待硬件**：GPIO 选脚与接线、TIM8 输入捕获或 EXTI 配置（`.ioc` 由用户管理，
  `ShotHost_EdgeFromISR` 尚未接入任何回调）；两板 CAN 抓包/负载/栈高水位/示波器验收；
  CAN2 `AutoBusOff`/`AutoRetransmission` 仍为 DISABLE（仅检测 Bus-Off，恢复按整车策略，
  如需自动恢复须由用户改 `.ioc` 重新生成）；H4 双向 ACK（依赖 D3/D4）、H5 交付报告；
  台架实测前不得宣称精度或已联通。
