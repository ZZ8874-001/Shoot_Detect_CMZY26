# CubeMX 配置对齐与手动重新生成对照

按用户要求，本轮直接更新两份 `.ioc`，由用户手动打开 CubeMX 并重新生成。没有调用 CubeMX 生成器，也没有改写当前生成的 C/H、Makefile 或链接脚本。

## 本轮修改

| 工程 | 配置 | 本轮处理 | 重新生成后的预期 |
|---|---|---|---|
| 检测板 | ADC DMA：DMA2_Channel3_IRQn | 抢占优先级从 0 改为 1，并标记为显式选择 | `MX_DMA_Init()` 生成 `HAL_NVIC_SetPriority(DMA2_Channel3_IRQn, 1, 0)`，与现有 `Board_InitRuntime()` 一致 |
| 检测板 | TIM6_DAC_IRQn | 从开启改为关闭 | `HAL_DAC_MspInit()` 不再启用 TIM6_DAC_IRQn，与现有运行时关闭该 IRQ 的行为一致；不影响 DAC 本身初始化和常开输出 |
| 检测板 | CAN1 | 显式记录 Normal、SJW=1、TTCM/AWUM/RFLM/TXFP=DISABLE | CAN 初始化值保持现状：Prescaler=5，BS1=12，BS2=3，自动重发和自动 Bus-Off 恢复开启 |
| 检测板 | TIM1/TIM15 | 显式记录 PSC=0、ARR=65535 | 保持当前采样计数级联参数 |
| 检测板 | TIM2/TIM16 | 显式记录 TIM2 PSC=0、TIM16 ARR=65535 | 保持 TIM2 ARR=99、CCR2=50、ETR/2 和 TIM16 PSC=79 的现状 |
| 上位机 | CAN1/CAN2 | 显式记录 Normal、SJW=1，TTCM/ABOM/AWUM/NART/RFLM/TXFP=DISABLE，位时间=1000 ns | CAN 初始化值保持现状：Prescaler=3，BS1=10，BS2=3；没有启用上位机的自动重发或 Bus-Off 恢复 |

新增 CAN 字段名称已与本机安装的 CubeMX `CAN-bxcan1_v1_1_Cube_Modes.xml` 核对。这里 `.ioc` 的 `NART` 参数在 CubeMX 数据库中的名称是 **Automatic Retransmission**，值直接对应 HAL 的 `AutoRetransmission`，不按寄存器缩写名称自行反转。

同时核对的项目包括：两端 CAN 生成代码、检测板 ADC 时钟分频/触发和采样计数链、HAL 时基，以及上位机现有任务名称、优先级、栈和服务入口。现有配置相符的部分保持原样。检测板 HAL 时基仍是 TIM7，云台仍是 TIM2；两路云台捕获 GPIO 尚未选定，本轮不新增引脚或 EXTI 分配。

应用层 CAN 过滤器、协议收发、DWT 累积计时、事件缓冲不写入 `.ioc`。它们仍由 `Bsp/`、`App/` 和 `Common/` 中的手写逻辑管理。现有运行时 IRQ 设置暂时保留，等待生成代码对照通过；本轮没有用运行时覆盖掩盖新旧生成配置差异。

## 当前验证状态

```powershell
py -3 tools/check_ioc_alignment.py --ioc-only
py -3 tools/check_adc_configuration.py
```

结果：93 项 IOC 配置检查通过；现有 ADC 差分配置检查通过。

完整配置/生成代码检查共 154 项，目前**预期有两项不通过**：当前生成代码仍将 DMA2_Channel3_IRQn 设为 0，仍启用 TIM6_DAC_IRQn。这正是等待用户手动重新生成的两项差异。本轮不将旧源码的编译结果当作新 `.ioc` 的生成验证。

## 生成前快照

54 个文件已备份到工作区的 Git 忽略构建目录：

`build/ioc-before-regeneration-20261231-154108/`

包含两端 `.ioc`、`Core/Src`、`Core/Inc`、`ODW_Gimbal/Src`、`ODW_Gimbal/Inc`、Makefile、链接脚本和上位机 Keil 项目文件。目录内 `manifest.json` 保存各文件 SHA-256；`build/ioc-alignment-baseline.txt` 指向这次快照。

已经用哈希确认，本轮 `.ioc` 修改之后，上述生成源码、头文件及构建文件与快照完全一致，只有两份 `.ioc` 变化。

## 手动重新生成后的对照

分别打开 `Shoot_Detect_CMZY26.ioc` 和 `ODW_Gimbal/C_Board_Standard_Robot.ioc` 生成。保留现有 MCU、工具链、固件包及 USER CODE，避免把包升级与本轮配置调整混在一起。若 CubeMX 自动整理参数顺序或省略默认字段，可查看实际参数值与生成结果，不以文本行数判断行为变化。

在仓库根目录执行：

```powershell
py -3 tools/check_ioc_alignment.py --compare-baseline
py -3 tools/check_adc_configuration.py
```

第一条命令会列出相对快照变化或丢失的文件，并检查两端关键初始化、任务配置及应用接入点。预期两个 IRQ 差异消失，CAN 和定时器数值保持一致。

还须留意生成器对自定义构建内容的处理：

- 检测板 Makefile 需要保留 `-include app.mk`，原链接分区和 `.adc_dma` 放置也需要保留。
- 上位机 Makefile 中已有的 `Application/`、`Bsp/`、`Components/` 源文件登记不能丢失；新增的 `Application/shot_host.c`、`../Common/shot_timing.c` 和 `-I../Common` 同样需要保留。
- `ShotHost_Init()`、`ShotHost_Service()`、`App_Init()`、`App_Loop()` 等 USER CODE 入口应保留，ChassisTask 仍只创建一次。
- ADC 主采样仍为 CH5 差分、4x/右移2、100 kS/s；OPAMP 保持 Follower。两路输出的 PA8/PA9 实际中心/离开映射保持原约定，不根据 CNT_INT 标签交换。

可以按需对单文件查看完整差异，例如：

```powershell
git diff --no-index -- build/ioc-before-regeneration-20261231-154108/Core/Src/main.c Core/Src/main.c
```

`git diff --no-index` 在有差异时返回 1 是正常行为。检查通过后，再运行驱动回归和两端构建；本轮没有代替用户生成、烧写或做硬件验证。
