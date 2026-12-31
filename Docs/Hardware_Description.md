# 光电检测模块 硬件描述文档

> 本文档由仓库内两张原理图（`Docs/Schems/`）与 STM32CubeMX 工程配置（`Shoot_Detect_CMZY26.ioc`、生成代码）整理而成。
> 原理图源文件为嘉立创 EDA 导出的 PDF（单页 A4），文中位号/参数均按图面读取；与 `.ioc` 不一致之处单独列在第 7 节。

## 1. 系统概述

对射式光电门由两块板组成，板间通过一根 4-pin 线缆连接：

| 板子 | 原理图文件 | 图签名称 | 版本 / 日期 | 功能 |
|---|---|---|---|---|
| **接收板** | `SCH_SHOOT_clasic_82_2026-12-20.pdf` | `SHOOT_classic_82` | V1.0，创建 2026-12-18，更新 2026-12-19 | STM32L432KBU6 + 光电二极管 + TIA 模拟前端 + CAN + 对外接口，系统主控板 |
| **发射板** | `SCH_Schem_SHOOT_bin_080_2026-12-20.pdf` | `Schem_SHOOT_bin_080` / 板名 `SHOOT classic bin 080` | V1.0，创建 2026-12-16，更新 2026-12-19 | LM3405 恒流 Buck 驱动 IR204A 红外 LED（发射管） |

两图均为「嘉立创EDA」导出，图签项目名 `SHOOT_cmzy`。

```
                 ┌───────────────────────── 接收板 SHOOT_classic_82 ─────────────────────────┐
 主机/导轨                                        │                                       │
 ── X1 (6pin) ── 5V/GND/CAN_H/CAN_L/CNT_INT_1/CNT_INT_2                                 │
                 │   ┌──────────┐   ADC_IR_RX_P/N                         CN1 (4pin) ───┼── 4pin 线 ── CN1 (4pin)
                 │   │ PD204-6C │──▶ TIA(OPA2320) ──▶ PA0/PA1 ──▶ 片内OPAMP1(PGA)       │              ┌─ 发射板 bin_080
                 │   └──────────┘        │ 去偏置伺服    ──▶ ADC1_IN8 / COMP2 vs DAC1   │              │ U2 LM3405 (Buck 恒流)
                 │                                  VREF_1V65                     PA6/TIM16_CH1 ──DIM──┼──▶ EN/DIM ─▶ U1 IR204A 红外LED
                 │   OSC1 20MHz ─▶ PA15/TIM2_ETR        TIM2 CH2(PB3)─R13─PB6/LPTIM1_ETR │  (5V ×2 + GND)│
                 │   TIM1 CH1/CH2 (PA8/PA9) ─▶ CNT_INT_2 / CNT_INT_1 ─▶ X1               │              └─ 指示LED1
                 │   CAN1(PA11/PA12) ◀─▶ U24 TJA1044 ◀─▶ CAN_H/CAN_L ─▶ X1               │
                 └───────────────────────────────────────────────────────────────────────┘
```

- **4-pin 板间线** 中只有 1 根信号线：接收板 MCU 的 `PA6 / TIM16_CH1` 输出调制（DIM）信号到发射板 LED 驱动器 `EN/DIM`；其余 3 根为电源（5V ×2、GND）。
- 接收板对外（主机侧）为 **6-pin 接口 X1**：5V 供电输入、GND、CAN、两路计数/中断信号 `CNT_INT_1/2`。

---

## 2. 连接器与线缆定义

### 2.1 板间 4-pin 连接器 CN1（两端均为 HC-0.8-4PWT，0.8 mm 间距）

| pin | 接收板 CN1 网络 | 发射板 CN1 网络 | 说明 |
|---|---|---|---|
| 1 | `DIM_TIM6_CH1` | `DIM_IRT` | 调制/调光信号：MCU PA6(TIM16_CH1) → R14 22R → CN1.1 ——— 发射板 CN1.1 → R2 22R → U2 EN/DIM |
| 2 | `SUP_5VD` | `SUP_5V` | 5V 电源（由接收板提供） |
| 3 | `SUP_5VD` | `SUP_5V` | 5V 电源（与 pin2 并联） |
| 4 | `DGND` | `GND` | 电源地 |
| 5, 6 | `DGND` | `GND` | 连接器外壳固定脚，均接地 |

> 接收板原理图中该信号网络名为 `DIM_TIM6_CH1`，但 MCU 上 PA6 实际可用的输出定时器是 **TIM16_CH1**（`.ioc` 标签 `DIM_TIM16_CH1`）。

### 2.2 主机接口 X1（接收板，GH125-S06DCA-00，6-pin 1.25 mm）

| X1 pin | 信号 | 路径 / 说明 |
|---|---|---|
| 1 | `DGND` | 地（与外壳脚 7/8 相连） |
| 2 | `SUP_5VD` | 5V 输入，经保险丝 **F1** 后成为板内 `SUP_5VD` |
| 3 | `CNT_INT_2` | 经排阻 **RN1** 22Ω → MCU **PA8（pin 18）** |
| 4 | `CNT_INT_1` | 经排阻 **RN1** 22Ω → MCU **PA9（pin 19）** |
| 5 | `CAN_H` | 经排阻 **RN1** 22Ω 到 CAN_H 总线；U24 CANH；ESD 阵列 D2 |
| 6 | `CAN_L` | 经排阻 **RN1** 22Ω 到 CAN_L 总线；U24 CANL；ESD 阵列 D2 |
| 7, 8 | `DGND` | 外壳固定脚 |

- **RN1**：4 路 22Ω 排阻，串在 CAN_L / CAN_H / CNT_INT_1 / CNT_INT_2 上（源端/接口阻尼、限流保护）。
- **D2 SRV05-4**：TVS/ESD 保护阵列，VCC 接 `SUP_5VD`、GND 接 `DGND`，保护 CAN_H / CAN_L。
- 板内未见 CAN 终端电阻（120Ω）。

### 2.3 调试口 CN2（接收板 SWD_PORT，HC-0.8-3PWT，3-pin）

| CN2 pin | 信号 | 说明 |
|---|---|---|
| 1 | `DGND` | 地 |
| 2 | `SWDIO` | 经排阻 RN4 22Ω 到 MCU PA13；R25 10K 下拉到 DGND（图面灰色显示） |
| 3 | `SWCLK` | 经排阻 RN4 22Ω 到 MCU PA14；R18 10K 上拉到 SUP_3V3D（图面灰色显示） |
| 4, 5 | `DGND` | 外壳固定脚 |

> 调试口不带 3V3 供电脚（目标板由 X1 供电）。

---

## 3. 接收板 SHOOT_classic_82 详述

### 3.1 电源架构

```
X1.2 ──F1(保险丝)──▶ SUP_5VD ──▶ U22 HT7133 (LDO, 3.3V) ──▶ SUP_3V3D ──R4 2R2──▶ SUP_3V3A
                        │              │                        │                  │
                        ├─ CAN 收发器 VCC(5)                 MCU VDD/数字       OPA2320/传感器模拟电源
                        ├─ 发射板 5V（CN1.2/3）             RF/外设 3.3V       VREF_1V65 分压源
                        └─ D2 ESD VCC
DGND ◀────────── R9 2R2 ──────────▶ AGND     （数字地/模拟地单点通过 2.2Ω 电阻连接）
```

| 器件 | 参数 | 说明 |
|---|---|---|
| U22 | HT7133 | 3.3V LDO。VIN=pin2(`SUP_5VD`)，VOUT=pin3(`SUP_3V3D`)，GND=pin1(`DGND`) |
| C1 / C2 / C3 | 100nF / 4.7uF / 100uF | LDO 输入去耦（C3 极性电容） |
| C4 / C5 / C6 | 100uF / 100nF / 4.7uF | LDO 输出去耦（C4 极性电容） |
| R4 + C9 + C10 | 2R2 + 100uF + 100nF | `SUP_3V3D` → `SUP_3V3A` 模拟电源 RC 滤波 |
| R9 | 2R2 | `DGND` ↔ `AGND` 单点连接 |
| R1 + LED1 | 510R + LED | `SUP_3V3D` 3.3V 电源指示灯（LED1→DGND） |
| C97~C100 | 100nF / 1uF / 100nF / 1uF | MCU 电源去耦（`SUP_3V3D` 到 `DGND`；C97、C99 图面灰色显示） |
| L9 | 电感/磁珠（无标注值） | `SUP_3V3D` → MCU pin5 `VDDA/VREF+`（模拟电源隔离） |

### 3.2 模拟前端（光电接收链路）

```
 SUP_3V3A                          R2 120k ∥ C7 12pF
   │                              ┌───────┤├────────┐
   ├───[PD204-6C 光电二极管 LED2]─┤- U1.1 (OPA2320) ├──┬──R10 100R──▶ ADC_IR_RX_P ─▶ MCU PA1
   │        （反向偏置）           │-  +             │  │
   │      C12 12pF（灰色，跨接）   │  │             │  │
   │                  VREF_1V65 ─▶│+ │  pin1         │  │
   │                             └──┼───────────────┘  │
   │                                │ pin2(求和点)      │
   │                              Q1 集电极             │
   │                              (MMBT4401 NPN)        │
   │                                                  R3 220k
   │                                                    │
   │  VREF_1V65 源:  SUP_3V3A ─ R5 100k ─┬─ R6 100k ─ AGND       ┌─ R7 6.8M ∥ C8 1uF ─┐
   │                     C11 4.7uF ──────┤                        │                    │
   │                        R11 100R ──▶ ADC_IR_RX_N ─▶ MCU PA0   ├─ U1.2 (OPA2320) ────┤ (pin7 输出)
   │                                    │  (也接 U1.1 pin3 +)     │  pin6(-)  pin5(+)=VREF_1V65
   │                                                             └────────────────────┘
   │                                 U1.2 pin7 ──R21 2k4──┬──▶ Q1 基极      Q1 发射极 ──R16 100R──▶ AGND
   │                                                      └──R20 1k1──▶ AGND
   └── C13 1uF 去耦到 AGND
```

- **光电二极管 LED2 = PD204-6C**：PIN 光电二极管，图注 `6uA-PK`（峰值光电流量级），结电容标注 C12 = 12pF（灰色显示）。阴极接 `SUP_3V3A`、阳极进 TIA 求和节点（反向偏置）。
- **TIA（跨阻放大）U1.1 = OPA2320AIDRGR**（双运放 A 通道）：
  - 反相输入 pin2 = 光电二极管阳极（求和节点）；同相输入 pin3 = `VREF_1V65`；
  - 反馈网络：**R2 = 120kΩ ∥ C7 = 12pF**（跨阻增益，图注 `Gain=101.6dB(V/A)`，即 20·log10(120kΩ) ≈ 101.6 dBΩ ≈ 120 kV/A）；
  - 输出 pin1 经 **R10 100R** 到网络 `ADC_IR_RX_P` → MCU **PA1（pin 7）**。
- **1.65V 基准 `VREF_1V65`**：`SUP_3V3A` 经 R5 100k / R6 100k 分压，C11 4.7uF 对 AGND 滤波；同时经 **R11 100R** 输出到 `ADC_IR_RX_N` → MCU **PA0（pin 6）**。即 ADC 前端是「TIA 输出 vs 1.65V 基准」的伪差分对。
- **直流背景光去除（去偏置伺服）U1.2 = OPA2320AIDRGR**（B 通道）：
  - R3 220k 从 U1.1 输出取样，进入 U1.2 反相端（pin6）；反馈 **R7 6.8M ∥ C8 1uF**（积分器/低通），同相端 pin5 = `VREF_1V65`，输出 pin7；
  - pin7 经 **R21 2k4** 驱动 NPN 三极管 **Q1（MMBT4401LT1G）** 基极，基极另有 **R20 1k1** 到 AGND；发射极经 **R16 100R** 到 AGND；集电极接 TIA 求和节点；
  - 作用：将 TIA 输出的平均值钳在 1.65V，Q1 从求和节点吸走光电二极管的直流（环境背景）电流，只留下调制交流分量给 TIA 放大。
  - 图面批注：`R18&R20分压，去偏置 实际分压网络满足基极工作点约0.5V和运放输出1.65V即可`（批注中位号 R18 与本图电路不对应，R18 实际是 SWD 口上的 10K 电阻，疑为旧版批注遗留）。
- 运放供电：U1 pin8 = `SUP_3V3A`，pin4 = `AGND`；C13 1uF 去耦。

### 3.3 MCU 片内模拟链路（`.ioc` 配置）

**当前0.2.0配置更新：** 用户已将规则序列改为CH5差分，正端PA0（1.65 V参考）、负端PA1（TIA）；OPAMP1保留Follower，PA0→PA3。CH8不再参与主采样和自动检查，仅保留显式维护观察。COMP2仍看PA3参考跟随器，并非差分主信号；下文PGA链路为历史设计。当前校准、码值及共模边界见[差分对齐说明](ADC5_Differential_Alignment.md)。正常启动暗场通过后自动100%开启发射，再检查并标定有光静态背景；新时序见[初始化说明](Startup_Sequence_Audit.md)。

**2026-12-30核对补充**：以下描述包含原设计意图，不能据此认定当前PGA已经构成以1.65V为中心的差分放大器。当前PA1在PGA配置中是外部反馈/滤波节点，低阻信号驱动或PA0/PA1硬短接会改变闭环；其等效传输不能直接按差分增益2计算。[OPAMP输入路由调查](OPAMP_Input_Routing_Investigation.md)

外部 TIA 输出（PA1）与 1.65V 基准（PA0）进入 MCU 后，使用片内模拟外设做第二级调理与检测：

1. **OPAMP1（PGA 模式，增益 2）**
   - 同相输入 VINP = **PA0**（`ADC_IR_RX_N` = VREF_1V65）
   - 反相输入 VINM = **PA1**（`ADC_IR_RX_P` = TIA 输出；PGA 模式下反相端接外部信号作滤波/反馈输入）
   - 输出 VOUT = **PA3**（网络 `ADC_IR_RX_OUT`，原理图上未接其它板级网络，仅片内使用）
   - `PowerSupplyRange=HIGH`、`PowerMode=NORMAL`、factory trimming。
   - 语义：以 1.65V 为共模，把外部 TIA 相对 1.65V 的摆幅再放大（G=2）后送往 ADC/比较器。
2. **COMP2（比较器，作为阈值检测）**
   - 同相输入 INP = **PA3**（即 OPAMP1 输出，虚拟引脚 `VP_COMP2_VS_DACOUT1` 模式 `COMP_INPUT_PLUS_IO3`）
   - 反相输入 INM = **DAC1_CH1**（内部 DAC 输出，可编程阈值）
   - 输出极性非反相、无迟滞（`COMP_HYSTERESIS_NONE`）、高速模式；输出未映射到引脚。
3. **DAC1（阈值源）**
   - 仅 CH1，内部连接（`DAC_CHIPCONNECT_ENABLE`），无触发、缓冲关闭，输出只供 COMP2 反相端。
4. **ADC1**
   - 通道 = **ADC 通道 8 = OPAMP1 内部输出**（`VP_ADC1_OPAMP1_OUT`，非引脚通道）；
   - 12-bit、右对齐、单次转换（Scan/Continuous 关）、采样时间 2.5 cycles、Overrun = `DATA_PRESERVED`；
   - 外部触发 = **TIM2_CC2 上升沿**（与发射调制同步采样）；
   - **DMA1_Channel1**：请求 0（ADC1），外设→内存，半字、内存地址递增、Normal 模式（每次触发搬运一次，需软件重装）。

### 3.4 发射调制 / 定时链路

```
20MHz 有源晶振 OSC1 ──R8 2R2──▶ ADC_OSC20 ─▶ PA15 (TIM2_ETR, 外部时钟模式2)
          TIM2 (32-bit) ── CH1 OC(无输出) ── TRGO=OC1REF ──▶ TIM1 从模式复位(ITR1)
                          ├── CH2 PWM(PB3) ──net TIM2_OSC──R13 2R2──▶ PB6 (LPTIM1_ETR)   ※ PB3 与 PB6 经 R13 相连
                          ├── CC2 ──▶ ADC1 外部触发
                          └── (CH2 输出即 PB3)
TIM1 (16-bit) CH1(PA8) / CH2(PA9) 输出比较(无输出) ──▶ CNT_INT_2 / CNT_INT_1 ──RN1──▶ X1.3 / X1.4（主机）
TIM15 (16-bit) 从模式复位(ITR0 = TIM1_TRGO)
TIM16 CH1 PWM ──▶ PA6 ──R14 22R──▶ DIM_TIM6_CH1 ──CN1.1──▶ 发射板 EN/DIM
```

| 外设 | 引脚 | 配置要点 |
|---|---|---|
| OSC1 | — | 20MHz 三态有源晶振（VDD=SUP_3V3D，Tri-state=高=使能），输出经 R8 2R2 → `ADC_OSC20` → PA15；C89 1uF 去耦 |
| TIM2 | ETR=PA15；CH2=PB3；CH1 无引脚 | 32-bit，PSC=0，ARR=0xFFFFFFFF；**外部时钟模式 2（ETR）**，来源即 20MHz 晶振；CH1 输出比较(定时模式，无输出)；CH2 PWM1；TRGO = OC1REF |
| TIM16 | PA6 | 16-bit，PSC=0，ARR=65535；CH1 PWM1 → 网络 `DIM_TIM6_CH1`，经 R14 22R 到 CN1.1 |
| TIM1 | PA8(CH1)、PA9(CH2) | 16-bit，PSC=0，ARR=65535；内部时钟；**从模式复位，触发源 ITR1 = TIM2_TRGO**；CH1/CH2 输出比较（定时模式）；TRGO=RESET |
| TIM15 | 无引脚 | 16-bit，内部时钟；**从模式复位，触发源 ITR0 = TIM1_TRGO**；TRGO=RESET |
| LPTIM1 | ETR=PB6 | 内核时钟=PCLK；CKSEL=外部时钟(ULPTIM)、COUNTMODE=外部计数；IN1 复用=**COMP1_OUT**（`LPTIM_OR.OR_0=1`，但 COMP1 未启用）；IN2=GPIO；触发源 TRIGSEL=0（GPIO/外部触发引脚，即 PB6）；上升沿；无滤波；输出极性高 |
| TIM7 | — | HAL 1ms 时基（替代 SysTick），NVIC 优先级 15 |

> RM0394 依据：TIM1 ITR1 = TIM2_TRGO（Table 139）；TIM15 ITR0 = TIM1_TRGO（Table 146）；LPTIM1 TRIGSEL 0 = GPIO 外部触发（Table 155/165），IN1SEL 1 = COMP1_OUT（RM0394 §30.4.3/§31.7.9）。

### 3.5 CAN 接口

- **U24 = TJA1044GTK/3Z** CAN 收发器（SO8）：
  - TXD(pin1) ← `CAN1_TX`（MCU PA12，经 RN4 22Ω）
  - RXD(pin4) → `CAN1_RX`（MCU PA11，经 RN4 22Ω）
  - VCC(pin3) = `SUP_5VD`，C96 1uF（0805）去耦；VIO(pin5) = `SUP_3V3D`
  - STB(pin8) = `DGND`（常开 Normal 模式）；EP(pin9) = `DGND`
  - CANH(pin7) → `CAN_H`，CANL(pin6) → `CAN_L` → 经 RN1 22Ω 到 X1.5/X1.6
- **CAN1（MCU）**：PA11=RX(AF9)、PA12=TX(AF9)；Normal 模式，Prescaler=16、BS1=1TQ、BS2=1TQ、SJW=1TQ，`.ioc` 计算波特率 **83.333 kbit/s**（CAN 时钟 4MHz / 16 / 3TQ）。未配置过滤器，未启动。

### 3.6 其它板级电路

| 电路 | 器件 | 连接 |
|---|---|---|
| 指示 LED | LED3 / R17 510R，LED4 / R19 510R | MCU **PB0 (pin14) `IND_STAT`** → 510R → LED3 → DGND；**PB1 (pin15) `IND_SHOOT`** → 510R → LED4 → DGND（GPIO 推挽输出，默认低） |
| 复位 | R12 5k1、J1 短接点 | `RST`(pin4) 经 R12 5k1 上拉 `SUP_3V3D`；J1 焊点短接可将 RST 拉 DGND |
| 启动 | R15 5k1 | `PH3/BOOT0`(pin31) 经 R15 5k1 下拉 DGND（从主闪存启动） |
| 时钟 | OSC1 20MHz | 仅作 TIM2 外部时钟（PA15），MCU 系统时钟用内部 MSI，PC14/PC15 悬空（无 32.768k 晶振） |
| 串阻 | RN4 22Ω（4 路） | CAN1_RX / CAN1_TX / SWDIO / SWCLK 与 MCU 之间 |
| 串阻 | R14 22R、R13 2R2、R8 2R2 | PA6→DIM、PB3↔PB6、OSC1→PA15 |
| 安装孔 | S1/S2/S3 | M3 螺丝孔 |
| 未用引脚 | — | PA2、PA4、PA5、PA7、PA10、PB4、PB5、PB7、PC14、PC15 均标 ✕ 悬空 |

### 3.7 接收板 MCU（U19 STM32L432KBU6，UFQFPN32）引脚对照表

| 物理 pin | 端口 | 原理图网络（classic_82） | `.ioc`/`main.h` 配置与标签 |
|---|---|---|---|
| 1 | VDD | SUP_3V3D | 电源 |
| 17 | VDD | SUP_3V3D | 电源 |
| 5 | VDDA/VREF+ | SUP_3V3D 经 L9 | 模拟电源 |
| 16, 32 | VSS | DGND | 地 |
| 33 | EP | DGND | 底部散热焊盘 |
| 4 | NRST | RST：R12 5k1↑3V3D，J1→DGND | 复位 |
| 31 | PH3/BOOT0 | 经 R15 5k1 → DGND | BOOT0=0 |
| 2, 3 | PC14/PC15 | 悬空 | — |
| 6 | PA0 | `ADC_IR_RX_N`（VREF_1V65 经 R11 100R） | 模拟共享：OPAMP1_VINP / ADC1_IN5；标签 `ADC_IR_RX_NN` |
| 7 | PA1 | `ADC_IR_RX_P`（TIA 输出经 R10 100R） | 模拟共享：OPAMP1_VINM / ADC1_IN6；标签 `ADC_IR_RX_NP` |
| 8 | PA2 | 悬空 | — |
| 9 | PA3 | `ADC_IR_RX_OUT`（片内 OPAMP1 VOUT，不接外部） | 模拟共享：OPAMP1_VOUT / COMP2_INP；标签 `IR_RX_OUT` |
| 10, 11 | PA4, PA5 | 悬空 | — |
| 12 | PA6 | `DIM_TIM6_CH1`（经 R14 22R → CN1.1） | TIM16_CH1 PWM；标签 `DIM_TIM16_CH1` |
| 13 | PA7 | 悬空 | — |
| 18 | PA8 | `CNT_INT_2`（RN1 22R → X1.3） | TIM1_CH1 输出比较；标签 `CNT_INT1` ⚠ 见第 7 节 |
| 19 | PA9 | `CNT_INT_1`（RN1 22R → X1.4） | TIM1_CH2 输出比较；标签 `CNT_INT2` ⚠ 见第 7 节 |
| 20 | PA10 | 悬空 | — |
| 21 | PA11 | `CAN1_RX`（RN4 22Ω → U24 RXD） | CAN1_RX（AF9） |
| 22 | PA12 | `CAN1_TX`（RN4 22Ω → U24 TXD） | CAN1_TX（AF9） |
| 23 | PA13 | `SWDIO`（RN4 22Ω → CN2.2） | SWDIO |
| 24 | PA14 | `SWCLK`（RN4 22Ω → CN2.3） | SWCLK |
| 25 | PA15 | `ADC_OSC20`（OSC1 20MHz 经 R8 2R2） | TIM2_ETR（AF2，外部时钟模式 2）；标签 `TIM2_ETR_OSCIN` |
| 14 | PB0 | `IND_STAT`（R17 510R → LED3 → DGND） | GPIO 推挽输出 `IND_STAT`，初始低 |
| 15 | PB1 | `IND_SHOOT`（R19 510R → LED4 → DGND） | GPIO 推挽输出 `IND_SHOOT`，初始低 |
| 26 | PB3 | `TIM2_OSC`（与 PB6 经 R13 2R2 相连） | TIM2_CH2 PWM（AF1）；标签 `TIM2_CH2_BASE_OUT` |
| 27, 28 | PB4, PB5 | 悬空 | — |
| 29 | PB6 | `TIM2_OSC`（经 R13 2R2 到 PB3） | LPTIM1_ETR（AF1，外部触发）；标签 `LPTIM1_ETR_OSCIN` |
| 30 | PB7 | 悬空 | — |

---

## 4. 发射板 SHOOT classic bin 080 详述

发射板为恒流 Buck 型红外 LED 驱动器，只有电源去耦、功率级和 1 个指示灯，无 MCU。

### 4.1 连接器 CN1（HC-0.8-4PWT）

| pin | 网络 | 说明 |
|---|---|---|
| 1 | `DIM_IRT` | 来自接收板的调制信号 → R2 22R → U2 pin4 `EN/DIM` |
| 2, 3 | `SUP_5V` | 5V 电源输入（并联） |
| 4 | `GND` | 地 |
| 5, 6 | `GND` | 外壳固定脚 |

### 4.2 LED 驱动电路（U2 LM3405XMK/NOPB，恒流 Buck）

```
SUP_5V ──┬──▶ U2 pin5 VIN                    D1 1N5819WS ──▶ BOOST(pin1)
         │       │        BOOST(pin1) ───[C1 10nF]─── SW 节点 ──▶ L1 47uH ──┬─▶ IR204A(anode) ─▶ cathode ─▶ R1 1R8 ─▶ GND
         └───────┴─────── D1 阳极(VIN)─阴极→BOOST           │              ├─ C3 1uF ──▶ FB 节点(IR204A 阴极)
DIM_IRT ─R2 22R─▶ pin4 EN/DIM                              │              └─ C2 1uF ──▶ GND
                                                 SW(pin6) ──┘
                                                 D2 1N5819WS（阳极 GND，阴极 SW）——续流二极管
                                                 FB(pin3) ──▶ IR204A 阴极 / R1 顶端（电流采样）
U2 pin2 = GND
```

| 位号 | 型号/参数 | 作用与连接 |
|---|---|---|
| U2 | **LM3405XMK/NOPB**（SOT-23-6 恒流 LED Buck 驱动器） | pin1 BOOST、pin2 GND、pin3 FB、pin4 EN/DIM、pin5 VIN、pin6 SW |
| U1 | **IR204A** 红外发射 LED | 阳极接 L1 输出，阴极接 FB 采样点 / R1 |
| R1 | 1R8（1.8Ω） | 电流采样电阻（LED 阴极 → GND）；LM3405 FB 基准约 0.205V，对应 LED 电流 ≈ 0.205/1.8 ≈ **114 mA**（典型值推算） |
| L1 | 47uH | Buck 储能电感（SW → LED 阳极） |
| D2 | 1N5819WS | 续流肖特基（GND → SW），开关关断时续流 |
| D1 | 1N5819WS | 自举充电二极管（VIN → BOOST） |
| C1 | 10nF | BOOST–SW 自举电容（高边驱动供电） |
| C3 | 1uF | 与 IR LED 并联（阳极–阴极），平滑 LED 电流 |
| C2 | 1uF | L1 输出（LED 阳极）到 GND（图面灰色显示） |
| R2 | 22R | `DIM_IRT` 到 EN/DIM 的串联电阻；接收板 MCU 的 TIM16_CH1 PWM 由此控制发射管亮度/调制（EN/DIM 电平/PWM 调光） |
| U2 STB/EN | — | EN/DIM 同时作使能与 PWM 调光输入 |

### 4.3 电源去耦与指示

| 位号 | 参数 | 连接 |
|---|---|---|
| C4 | 100uF（极性） | `SUP_5V`–`GND` 输入储能去耦 |
| C5 | 10uF | `SUP_5V`–`GND` 去耦 |
| R3 + LED1 | 22R + 绿色 LED | `SUP_5V` → R3 → LED1 → GND（5V 电源指示）⚠ 22R 使指示电流约 130mA，偏大，疑为 2.2k 笔误（见第 7 节） |
| SCREW1~3 | M3 螺丝孔 | 机械安装 |

---

## 5. MCU 系统配置摘要（`.ioc`：STM32CubeMX 6.18.1，FW_L4 V1.18.2，GCC Makefile 工程）

**2026-12-28 驱动实现更新：以下5.1–5.4表格与第6–7节中的“当前配置”描述保留为原始硬件调查快照，不代表新固件运行值。** 当前为80 MHz HSI/PLL系统时钟、40 MHz同步ADC、CH5差分单rank/4x右移2、TIM2_TRGO 100 kHz、ADC DMA2_CH3循环、TIM1/TIM15外部时钟硬件级联、CAN 1 Mbit/s与TIM16 PSC79。DAC常开、PWM默认关闭；DAC/TIM16预留DMA不启动。板级接线和器件信息不变；当前配置及固件操作以[驱动联调说明](Driver_Bringup.md)和[固件架构](Firmware_Architecture_v0.01.md)为准。

### 5.1 时钟树

| 项 | 配置 |
|---|---|
| SYSCLK | **MSI 4 MHz**（MSIRANGE_6），无 PLL 到 SYSCLK；HCLK=PCLK1=PCLK2=4MHz，Flash latency 0，VOS1 |
| PLLSAI1 | 源 MSI 4MHz，M=1，N=16（VCO 64MHz），Q=DIV2 → 32MHz，R=DIV2 → 32MHz，P=DIV7；**ADC 时钟源 = PLLSAI1，32 MHz** |
| LPTIM1 内核时钟 | PCLK（4 MHz） |
| CAN 时钟 | 4 MHz（PCLK1），按 Prescaler=16 / 3TQ 得 83.333 kbit/s |
| HAL 时基 | TIM7 1 ms 中断（`stm32l4xx_hal_timebase_tim.c`），SysTick 关闭（`SysTick_Handler` 为空），`HAL_IncTick()` 在 `HAL_TIM_PeriodElapsedCallback` 中处理 |

### 5.2 NVIC

| 中断 | 抢占优先级 | 说明 |
|---|---|---|
| DMA1_Channel1_IRQn | 0 | ADC DMA |
| TIM6_DAC_IRQn | 15 | DAC |
| TIM7_IRQn | 15 | HAL 时基 |
| SysTick_IRQn | 15 | 未使用（时基为 TIM7） |

### 5.3 GPIO 配置（生成代码 `stm32l4xx_hal_msp.c`）

| 引脚 | 模式 | 外设复用 |
|---|---|---|
| PA0, PA1 | Analog ADC control | OPAMP1 VINP/VINM（共享 ADC1_IN5/IN6） |
| PA3 | Analog | OPAMP1 VOUT / COMP2_INP(IO3) |
| PA6 | AF14 | TIM16_CH1（PWM） |
| PA8, PA9 | AF1 | TIM1_CH1/CH2（输出比较） |
| PA11, PA12 | AF9 | CAN1_RX/CAN1_TX |
| PA13, PA14 | 串行线调试 | SWDIO/SWCLK |
| PA15 | AF2 | TIM2_ETR（外部时钟模式2） |
| PB0, PB1 | GPIO 推挽输出，初始低 | IND_STAT / IND_SHOOT |
| PB3 | AF1 | TIM2_CH2（PWM） |
| PB6 | AF1 | LPTIM1_ETR（外部触发） |

### 5.4 外设初始化要点（生成代码 `main.c`）

| 外设 | 关键参数 |
|---|---|
| ADC1 | 12-bit，右对齐，单通道（ch8 = OPAMP1_OUT），Scan 关，连续关，单次，外部触发 `ADC_EXTERNALTRIG_T2_CC2` 上升沿，采样 2.5 周期，Overrun 保留，DMA 连续请求关，ClockPrescaler 字段=`ADC_CLOCK_SYNC_PCLK_DIV1` |
| DMA1_Ch1 | ADC1 请求，外设→内存，半字，内存递增，Normal 模式，低优先级 |
| OPAMP1 | PGA 模式，增益 2，VINP=IO0(PA0)，VINM=IO0(PA1)，VOUT=PA3，high 电源范围，正常功耗，factory trim |
| COMP2 | INM=DAC1_CH1，INP=IO3(PA3)，输出非反相，无迟滞，无消隐，高速，窗口关闭，触发模式 NONE |
| DAC1 | CH1，无触发，输出缓冲关，芯片内部连接，factory trim |
| TIM1 | PSC=0，ARR=65535，内部时钟，并口无输出，从模式 RESET（ITR1），CH1/CH2 输出比较 TIMING 模式，TRGO=RESET |
| TIM2 | PSC=0，ARR=0xFFFFFFFF，ETR 外部时钟模式2（PA15），CH1 OC TIMING（无输出），CH2 PWM1，TRGO=OC1REF |
| TIM15 | PSC=0，ARR=65535，内部时钟，从模式 RESET（ITR0），TRGO=RESET |
| TIM16 | PSC=0，ARR=65535，内部时钟，CH1 PWM1，无死区 |
| LPTIM1 | 见 3.4 表格；内部时钟源选择 PCLK，触发源 TRIGSOURCE_0，输入1=COMP1 |
| CAN1 | Prescaler 16，Normal 模式，SJW/BS1/BS2=1TQ，AutoBusOff 关，AutoWakeUp 关，AutoRetransmission 关，FIFO 锁定关，TX FIFO 优先级关 |

---

## 6. 信号流小结（固件视角）

1. **发射路径**：`TIM16_CH1 (PA6)` PWM → `DIM_TIM6_CH1` → 4pin 线 → 发射板 `EN/DIM` → LM3405 恒流 Buck 驱动 IR204A，按 PWM 调制红外光；`TIM2` 以 20MHz 晶振（PA15/ETR）为时钟基准，`TIM2_CC2` 作为 ADC 采样触发，实现与发射同步的采样。
2. **接收路径**：IR204A 光 → PD204-6C → OPA2320 TIA（120kΩ 跨阻，1.65V 基准，带 Q1 去直流伺服）→ `ADC_IR_RX_P/N (PA1/PA0)` → 片内 OPAMP1 PGA(×2) → `PA3` → ADC1_IN8 采样（DMA 搬运）和/或 COMP2 与 DAC1 阈值比较。
3. **主机输出**：`TIM1_CH1/CH2 (PA8/PA9)` 输出 `CNT_INT_2/CNT_INT_1` → RN1 → X1 送至主机；`CAN1 (PA11/PA12)` ↔ TJA1044 ↔ `CAN_H/CAN_L` → X1；`PB0/PB1` 驱动状态/射击指示 LED。
4. **计数/定时链**：`TIM2_CH2 (PB3)` 经 R13 2R2 同时送入 `PB6 (LPTIM1_ETR)`；`TIM2_TRGO(OC1REF)` → `TIM1` 从模式复位；`TIM1_TRGO` → `TIM15` 从模式复位（当前配置见第 7 节）。

---

## 7. 原理图 / `.ioc` 差异与疑点清单

以下为实现固件前需要确认的要点：

1. **CNT_INT_1 / CNT_INT_2 命名互换**：原理图中 `CNT_INT_1` → PA9 (pin19)、`CNT_INT_2` → PA8 (pin18)；而 `.ioc`/`main.h` 中 PA8 标签为 `CNT_INT1`（TIM1_CH1）、PA9 为 `CNT_INT2`（TIM1_CH2）。即 **PA8 对应原理图 CNT_INT_2**，**PA9 对应 CNT_INT_1**。使用 `main.h` 宏名时注意与原理图网络名相反。
2. **DIM 网络名与定时器资源不符**：原理图网络 `DIM_TIM6_CH1`，实际 MCU 引脚 PA6 复用为 **TIM16_CH1**（`.ioc` 标签 `DIM_TIM16_CH1`）；TIM6 无外部引脚输出。
3. **PA15 网络名 `ADC_OSC20`** 来自 20MHz 晶振，但在 `.ioc` 中配置为 `TIM2_ETR`（外部时钟模式 2），并非 ADC 时钟源（ADC 时钟实际来自 PLLSAI1 32MHz）。两者功能不矛盾，但命名容易误解。
4. **PB3 与 PB6 经 R13 2R2 直连（网络 `TIM2_OSC`）**：`.ioc` 中 PB3 = TIM2_CH2 PWM 输出（`TIM2_CH2_BASE_OUT`）、PB6 = LPTIM1_ETR 输入（`LPTIM1_ETR_OSCIN`），即硬件把 TIM2_CH2 输出送入 LPTIM1 外部触发。
5. **LPTIM1 输入源配置**：`.ioc`/生成代码配置 LPTIM1 计数外部时钟、Input1 复用选为 **COMP1_OUT**（`LPTIM_INPUT1SOURCE_COMP1`），但 `.ioc` 启用的 IP 列表只有 COMP2，**COMP1 未被配置/初始化**；硬件上 PB6 (LPTIM1_ETR) 接自 TIM2_CH2。需确认 LPTIM1 到底由哪一路计数（若需用 COMP1，需在 CubeMX 中启用 COMP1；若用 PB6 引脚，IN1 应选 GPIO 且计数源/触发配置需相应调整）。
6. **TIM15 触发链**：TIM15 配置为从模式复位、触发源 ITR0 = TIM1_TRGO，但 TIM1 的 TRGO 当前配置为 `TIM_TRGO_RESET`（即禁用有效输出）；按现状 TIM1 不会给 TIM15 提供触发，需在固件里按需设置 TIM1 TRGO。
7. **ADC 时钟字段**：ADC 时钟源为 PLLSAI1（异步时钟 32MHz），但 `hadc1.Init.ClockPrescaler` 填的是 `ADC_CLOCK_SYNC_PCLK_DIV1`（同步时钟枚举）；HAL 中异步时钟源通常配 `ADC_CLOCK_ASYNC_DIVx`，建议核对（否则可能初始化或分频行为异常）。
8. **OPAMP1 输入端极性**：PA0(`ADC_IR_RX_N`)=VREF_1V65 接 OPAMP1 VINP(+)，PA1(`ADC_IR_RX_P`)=TIA 输出 接 VINM(−)。PGA 配置为“反相端接 GPIO 作外部滤波/反馈”接法；固件换算输出与阈值（COMP2/DAC1）时注意该极性与 "P/N" 命名。
9. **CAN 波特率与终端**：`.ioc` 计算波特率 83.333 kbit/s（Prescaler=16、BS1=1TQ、BS2=1TQ），非常规速率，需确认是否目标值；板内无 120Ω 终端电阻，需主机侧或线缆端提供；TJA1044 STB 固定接地（无待机控制）。
10. **发射板 R3 = 22R 指示 LED**：5V 经 22R 驱动 LED1，电流约 (5−Vf)/22 ≈ 130 mA，对指示灯过大，疑似应为 2.2k 等级，请核对 BOM。
11. **灰色器件**：图面中 C2、C6、C10、C12、C97、C99、R18、R25 等以灰色显示（颜色含义未在图面说明，可能为不贴装/DNP 预留），贴片/BOM 时需确认。
12. **模拟前端批注位号**：图中批注 “R18&R20分压，去偏置…” 中的 R18 在当前电路（R16 100R、R20 1k1、R21 2k4 等）并不存在对应位置（R18 为 SWD 口 10K 电阻），疑为旧版遗留说明。
13. **复位 `J1 短接点`**：J1 为 RST 对 DGND 的焊接短接点（正常不短接，仅用于手动复位/调试）。

---

## 8. 参考资料索引

| 文件 | 内容 |
|---|---|
| `Docs/Schems/SCH_SHOOT_clasic_82_2026-12-20.pdf` | 接收板原理图（SHOOT_classic_82，单页） |
| `Docs/Schems/SCH_Schem_SHOOT_bin_080_2026-12-20.pdf` | 发射板原理图（Schem_SHOOT_bin_080，单页） |
| `Docs/Menuals/DS11451.pdf` | STM32L432KB/KC 数据手册（DS11451 Rev 4） |
| `Docs/Menuals/ES0318.pdf` | STM32L432xx 勘误手册 |
| `Docs/Menuals/RM0394.pdf` | STM32L4x2 系列参考手册（RM0394 Rev 5） |
| `Shoot_Detect_CMZY26.ioc` | STM32CubeMX 工程配置（引脚/时钟/外设） |
| `TIA_sim.asc` / `TIA_sim.log` / `TIA_sim.raw` / `TIA_sim.op.raw` | LTspice 模拟前端仿真（ADA4622 运放 + 光电二极管模型，.ac 扫描；与最终原理图的 OPA2320 电路为参考/预研关系） |
