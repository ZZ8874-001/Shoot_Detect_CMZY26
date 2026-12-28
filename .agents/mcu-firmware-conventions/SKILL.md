---
name: mcu-firmware-conventions
description: 本用户 MCU/STM32 嵌入式固件开发习惯与约束（仓库结构、分层与命名、外设/DMA/ISR/Flash 资源使用、裸机主循环+时基模型、参数表与变体构建、发布流程、文档同步、台架调试方法、不可越界的红线）。当在 STM32/MCU 裸机固件工程里写代码、改驱动、加通信/Flash 持久化、做变体/发布、排查硬件问题时使用。
---

# MCU 嵌入式固件开发习惯（用户约定，可复制到其他工程）

从 Armor_Cmzy26_081（STM32L432KBU6 + CubeMX HAL，裸机无 RTOS）总结。示例来自该项目，规则本身是项目无关的。
**可移植用法**：把本目录整体复制到 `<工程>/.claude/skills/`（或用户级 `~/.claude/skills/`）即可生效。

## 1. 仓库结构与分层

- **CubeMX 生成区 ≠ 手写区**：`Core/`、`Drivers/`、`Makefile`、`.ioc` 是生成的；手写代码只放 `App/`（CubeMX 重生成不会碰）。
- **`App/` 分层，依赖只向下**：`bsp/`（外设驱动）← `detect/`、`comm/`（算法/协议）← `app/`（编排）。**`detect/` 绝不 include `comm/`**；中断/回调/日志的跨层例外要在约定文档里逐一登记。
- **`board.h` 是外设句柄 `extern` 的唯一入口**；别处禁止 `extern huart1` 之类。
- **`App/README.md`（或同级约定文档）**记录：命名前缀、include guard、中断所有权表、目录树、扩展配方、设计文档章节映射。放新模块前先看它。
- **构建清单**：`app.mk` 显式列 `APP_SOURCES`，被 CubeMX 的 Makefile 以 `-include app.mk` 引入（必须在 `C_INCLUDES` 之后、`OBJECTS` 之前）。Makefile 按 `notdir` 扁平化对象 → **文件名全局唯一**。
- **文档地图**：根 `CLAUDE.md`/`AGENTS.md` = 工程地图与硬约束；`Docs/` = 协议权威（`CAN_PROTOCOL.md`、帧格式、操作手册、设计文档）；代码与文档冲突时**以代码为准并回头修文档**。
- 生成文件（`.ioc`/`Core/`）是引脚/外设的权威来源（原理图可能有标错）；`compile_commands.json` 手工维护、gitignored。

## 2. 命名与代码风格

- **模块前缀**（`ADS131M04_`、`HitDetect_`、`Cal_`、`App_Log_`、`BoardComm_`、`HostCmd_`、`StateMachine_`…）+ 类型后缀 `_t` + 模块私有符号 `static` + 宏全大写。
- include guard `APP_<文件名大写>_H`；头文件顺序：本模块头 → `board.h`/`main.h` → 标准库 → 下层头。
- **中文注释**；注释写"为什么/决策/日期"，不写复述代码。桩标 `TODO(Step N)`，完成即删。
- **单一真相源**：常量只在唯一位置定义（默认参数只在 `Cal_GetDefaults()`、变体常量只在 variant header）；文档里的数字不可信——读代码。
- 显式整数位宽与 cast；避免隐式提升；MCU 上优先整数/定点（如相关度用 `num/(den>>10)` 防 u64 溢出）；浮点只用于标定系数等。
- 布局用 `_Static_assert` 钉死（记录结构体大小、Flash 页号、地址）；改了 struct 就让编译失败提醒同步存储格式。
- CRC32 等小算法按分层约定在每个模块留独立副本（不跨层共享符号）：反射多项式 `0xEDB88320`，init/final XOR，与 Python `zlib.crc32` 一致。

## 3. 资源使用（外设 / DMA / 中断 / Flash / 内存）

- **中断归属表**：每个 `HAL_xxxCallback` 全库唯一 owner，按 `huart->Instance` 等分发；表在约定文档里。新增回调先登记。
- **中断铁律（R17）**：ISR 只置标志/启动 DMA/计数/拷小帧；**不在 ISR 里发 CAN、解析协议、写 Flash、打日志**。协议处理一律主循环。
- **共享数据**：写指针仅 ISR、读指针仅主循环、槽状态原子标志；环形缓冲固定深度，满则丢并计数（`s_drop`/`s_err` 标量）。
- **DMA 优先于高频中断**：ADC 连续采样用 DMA 环、UART RX 用 DMA + IDLE 轮询 + 主循环计数器排空（零接收中断）——高频中断会与其它中断打架丢字节。
- 不使用动态内存、不用递归、循环有界；阻塞操作带超时/看门狗（如 DMA TX 100 ms 看门狗：完成回调失效时强制释放并计数，避免整条通路永久挂死）。
- **Flash 持久化**：先画页布局表，已用页 `_Static_assert` 钉死，新持久化向下生长；**擦/写只在主循环/初始化**；断电安全（双槽跨页 + seq + CRC，或"读不擦页、只在写时擦"的方案 B）；Load 纯读、回读校验、错误码留标量；**镜像必须低于持久化页起址**——每次构建查 `arm-none-eabi-size` 与 `.map` 末址。
- **参数表**：单个 `hit_param_t` 式 struct + `Cal_GetDefaults()` 唯一默认源；可调参数只开精选白名单（范围表固件/上位机双端一致、双端校验、越界回 `err range=`）；改参数走"取副本→改→校验→原子应用→各模块 UpdateParams"。
- **硬件变体用编译期宏**：集中在一个 header（`board_variant.h`），非法组合 `#error`；`app.mk` 用 `ARMOR_VARIANT=...` 映射成 `-D...`。**启动横幅打印 版本+变体+关键常量+时钟**——CAN/状态帧不带版本时它是唯一判别烧写变体的手段。

## 4. 代码模型与运行方式（裸机）

- `App_Init()`：按依赖顺序初始化，**1 kHz 时基 `HAL_TIM_Base_Start_IT` 显式放在最后**（避免 tick 命中半初始化模块；CubeMX 只生成 Init 不 Start）。
- `App_Loop()`：固定顺序、每步非阻塞（自检 → 帧消费 → 检测 → 事件 → 诊断日志 → 波形发送 → 命令解析 → 通信 → 日志 flush）；**每圈最多发一帧 CAN / 消费一帧 ADC** 保护采样路径。
- `App_OnTick1ms()`：状态机/灯相位每 ms；慢任务分频（20 Hz/1 Hz）；诊断快照 1 s。
- **状态机**：显式枚举 + 顶层优先级门（故障 > 校准 > 离线 > 其余）+ 每态驻留计时；所有退出路径收口到单一函数；状态机与灯效分离，灯效由状态机写 `SetEffect`。
- 上电自检为非阻塞状态机（~1 s），期间继续喂检测管线不饿死数据流。
- **日志**：USART 高波特率（921600）+ 非阻塞 ring buffer（每圈 2 字符排空）；文本 `[TAG]` 行（`[HIT]`/`[CONF]`/`[CMD]`/`[CAL]`）与二进制帧（magic+version+len+payload+CRC32）共存；帧格式写进 `Docs/`，上位机按 magic+长度+CRC 重同步。
- **调试变量约定**：运行时可观测量一律暴露为**标量**全局 `s_xxx`（Ozone CSV 导不出数组）；加状态时加标量而不是指望调试器展开结构体；Ozone `.jdebug` 里预置 Watch/Timeline。

## 5. 通信约定

- 固定帧/固定 ID（CAN 11-bit 标准帧，无 ISO-TP/TLV）；枚举 → NodeID → READY 门控；业务帧带 sequence + ACK + 100 ms 重试；心跳只看**正确寻址到本板**的请求（枚举/兄弟板不算）。
- 接收 ISR 只把帧入队，主循环分发；协议文档是唯一权威，改代码必同步 `Docs/CAN_PROTOCOL.md` 等。
- 上位机↔板的下行命令通道（如 UART HCMD）：magic+version+cmd+len+payload+CRC32；一次性一令；板回文本 ACK（`[CMD] ok/err …`）走日志通道；Flash 操作前检查 busy/自检状态。

## 6. 构建、变体与发布

- `make -j` → `build/<TARGET>.{elf,hex,bin,map}` + `.lst`；`arm-none-eabi-size` 与 map 末址是构建门；要求零警告。
- **每个变体独立且全新的 `BUILD_DIR`**（对象规则不跟踪 `-D`，复用会混编）；`mkdir` 无 `-p`，父目录先建；`make clean` 删整个 `BUILD_DIR`。
- 发布脚本（如 `tools/release_build.py`）：编译全部变体 → `release/<ver>/firmware/<variant>/…{elf,hex,bin,map}` + 上位机 EXE + `README.md` + `SHA256SUMS`；只写自己的目录；git 只 `add` 白名单路径（不 `git add -A`，避开嵌套仓库）。
- 版本号写进固件启动横幅和上位机窗口标题；release README 写变体矩阵、烧录命令、**烧写后判别方法**（启动日志）+ 校验命令 + 已知限制。

### CubeMX 重生成检查清单（每次 regen 后逐条过）

1. Makefile 重新追加 `-include app.mk`（位置：`C_INCLUDES` 后、`OBJECTS` 前）；
2. USER CODE 块 `Includes` / `2` / `3` 仍含 `App_Init()` / `App_Loop()`；
3. NVIC：`USART1_IRQn` 等用到的全局中断必须使能（丢了 TX DMA 完成回调不来，波形帧+文本全停）；
4. 恢复手加在 `Core/` 里、不在 USER CODE 的守卫（如 `#if defined(ARMOR_HW_082)` 的 `SystemClock_Config` / `HAL_ADC_MspInit` PLLSAI1 源/M）；
5. `app.mk` 文件名仍全局唯一。

## 7. 测试与台架调试

- 无 MCU 测试框架：把纯逻辑（解析/分析/协议层）做成**零 Qt / 可 CLI** 模块，配 `tools/selftest_*.py` + GUI 冒烟（offscreen 驱动真窗口回放黄金抓包）；**黄金抓包/样例是资产，不随意重生成**。
- 不替用户烧板：烧写/上板永远等用户明确要求；烧后靠启动横幅 + `[TAG]` 日志 + Ozone 标量验证，台架清单写进发布 README。
- 排查顺序：**读代码/解寄存器 → 再下结论**；示波器探头要到 MCU 引脚（不能只看总线）；ACK 只证明 TX 被收到；用"现象→原因→处理"判读表；Ozone CSV/串口日志证据优先于猜测。
- 已知坑（同类项目通用）：
  - CubeMX regen 静默冲掉 USER CODE/NVIC/手加守卫（编译能过，上板挂死）；
  - HAL UART 错误分支清 FE/NE 会把 RDR 里的字节读走丢掉 → 关 EIE 或直接用 RX DMA；
  - STM32L4 的 PLLSAI1 与主 PLL 共用源和 M；不同源/分频会让 `HAL_RCCEx_PeriphCLKConfig` 失败进 `Error_Handler`；
  - bxCAN `MCR.DBF` 复位默认 1 —— 调试器 halt 内核时 CAN 冻结，单步调试会制造"收不到帧"的假象（可能是 REC 暴涨）；
  - Windows `Path.exists()` 对不可达 UNC 路径抛 `PermissionError`，不是返回 False。

## 8. 日常开发约束（红线）

- **不烧板、不 `git commit`/`push`/打 tag 除非用户明确要求**；不加 ISO-TP；不改 CAN 枚举/业务 ID 格式与 UID 排序；NodeID 不落 Flash。
- **不破坏本地数据**：`config.json`、`calib/`、`test/` 黄金样例、用户日志、仓库根 `build/`（固件产物）不可被脚本覆盖/删除；构建与打包产物只写独立目录（`release/`、`dist/`、`pyi_build/`）。
- 嵌套只读子仓库（如 `SHOOT_*`、`Driver_Examples/*`）不编辑、不入父仓库历史。
- **改代码必同步文档**（`CLAUDE.md`、`Docs/`、`README.md`）；文档与代码冲突以代码为准并回修文档。
- 工作方式：先**只读调查**（给文件:行号与数据），需要时先给**计划**（plan mode / ExitPlanMode）再动手；小修直接改并跑对应自测/构建门；**最小改动**、保留既有语义与注释风格；不确定的设计取舍用 AskUserQuestion 问。
- 用户要中文回答、表格化、精确（寄存器位、数值换算、文件:行号），结论先行。

## 9. 新工程 bootstrap 清单

- [ ] `App/{bsp,detect,comm,app}` 分层 + `board.h` + `app.mk` + `-include app.mk`（regen 后补）
- [ ] `App/README.md` 约定文档（命名/守卫/中断归属/扩展配方）
- [ ] `CLAUDE.md` 工程地图（构建、引脚外设表、Flash 页表、文档地图、红线）
- [ ] Flash 页布局图 + `_Static_assert`；参数 store 双槽 + CRC；镜像末址检查门
- [ ] 启动横幅（版本+变体+关键常量）；`[TAG]` 日志格式；调试标量命名 `s_xxx`
- [ ] 变体宏 + `#error` 互斥校验 + 独立 BUILD_DIR 规则
- [ ] 零 Qt 逻辑层 + `tools/selftest_*.py` + 黄金样例；发布脚本 + SHA256SUMS
