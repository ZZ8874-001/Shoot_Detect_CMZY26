# 0x200000：最低供电门与板级供电拓扑

**历史记录：** 当前0.2.0已移除临时旁路及寄存器镜像/大故障快照；本文保留当时调查证据，旧探针字段和构建选项不代表现行接口。当前流程为暗场后自动100%发射并完成有光静态标定，见[完整时序](Startup_Sequence_Audit.md)和[联调说明](Driver_Bringup.md)。

## 记录已证实什么

用户更新的 `dbgwatch/Ozone_Watched_Data_1_261230.csv` 是一次Watch快照，不是连续波形。该版本记录的SHA-256为`5ee2daed333a7095f9a838b8773eeaf7995aa9ad6fcfd31c7dff6eefba2ebb16`；本轮未修改CSV。

| 字段 | 值 | 能确认的结论 |
|---|---:|---|
| `s_app.faults` | 0x200000 | bit21，电源确认等待超时 |
| `s_app.startup_stage` | 0 | 在最低供电门，未进入ADC内核初始化 |
| `s_app.startup_elapsed_ms` | 92648 | 启动约92.65秒，不能解释成仅差一点上电裕量 |
| `s_power.sr2/first_failure_sr2` | 33024 = 0x8100 | PVMO4=1、PVDO=0；bit8为REGLPS，不参与最低门 |
| `s_power.minimum_ready/qualified` | 0/0 | 最低门未通过，实测资格未建立 |
| `s_adc.calibrations/diagnostic_groups` | 0/0 | 手写ADC校准/诊断未运行；ADC的MX配置已完成 |
| `s_app.vdda_mv/diag_vrefint` | 0/0 | 尚未测量，不能读成实际VDDA为0 |
| `s_app.communication_ready/communication_faults` | 1/0 | CAN就绪，与此阻塞无关 |

因此可以定位软件阻塞条件为PVMO4；不能由这份记录认定ADC内部VREFINT失效、1.65 V接收参考失效，或者实际VDDA低于门限。该CSV未给出PWR_CR2及引脚电压，也没有PVM输出连续波形。

## 门控设计修正的依据

本板[硬件文档](Hardware_Description.md)明确：MCU pin5 `VDDA/VREF+` 由 `SUP_3V3D` 经L9供电；VDD也来自同一3.3V。它不是可以独立开关的模拟电源。接收链 `SUP_3V3A` 经R4滤波，外部1.65V节点经分压获得，不能与MCU VDDA/VREF+混为一谈。

RM0394 §5.2.3规定：电源外接VDD时可以不启用PVM确认存在；对独立VDDA才给出使能PVM3/PVM4并等待状态清零的流程。AN4555同时说明单电源场景可通过外部滤波电路把VDDA接到VDD。[ST RM0394 §5.2.3](https://www.st.com/resource/en/reference_manual/dm00151940-stm32l432xx-advanced-arm-based-32-bit-mcus-stmicroelectronics.pdf#page=140)、[ST AN4555 §2.1.1](https://www.st.com/resource/en/application_note/an4555-getting-started-with-stm32l4-series-and-stm32l4-series-hardware-development-stmicroelectronics.pdf#page=11)

0.1.5把独立VDDA的PVM4确认流程硬编码为本板所有ADC粗测的前置门，导致上述状态下永远得不到真实VREFINT读数。修正的是这项不匹配板级拓扑的强制门；**并未证明PVM4错误，也没有证明实际模拟电源正常。** 若L9断路或实际供电存在问题，仍应由引脚电压和ADC后续测量查明，不能用改门控替代硬件判断。

## 0.1.6-supply-topology

- `BOARD_VDDA_INDEPENDENT=0`为本板默认：最低门使用PVD，PVM4关闭；保留原监测建立和连续合格时间。
- 独立模拟电源变体使用编译宏`BOARD_VDDA_INDEPENDENT=1`：使能PVM4，仍要求PVDO和PVMO4均为0；不允许运行时调试器随意切换供电拓扑。
- 两种配置都先确认电源监测配置读回正确，不能把监测器未启用时的0旗标当作电源通过。
- 只有粗测前置门发生变化。VREFINT工厂值有效性、3.0–3.6V范围、100ms极差≤10mV、正式校准/复核、前端检查和暗场提交条件保持不变。
- 故障快照新增独立有效位，避免合法的`SR2=0`实测资格超时快照被后续事件覆盖。

新增`s_power`成员（附加在旧成员之后）：

| 字段 | 含义 |
|---|---|
| `cr2` | 当前PWR_CR2读回 |
| `status_gate_mask` | 默认0x0800；独立VDDA为0x8800 |
| `blocking_flags` | SR2中实际阻止最低门的位；只对当前策略有效 |
| `config_valid` | PVD等级/使能，以及独立模式下PVM4使能，均符合预期 |
| `vdda_independent` | 编译策略0同源、1独立 |
| `pvm4_enabled` | 当前PVM4使能读回；为0时不能把其状态位当作有效电压结果 |
| `first_failure_cr2/first_failure_valid` | 首次失败时配置及独立有效标记 |

同源配置中`(cr2 & 0x0F)==0x0D`、`pvm4_enabled=0`为正常预期。最低门通过只允许ADC取得真实读数，`qualified`仍等待实测，不意味着已经测得3.3V。

## 验证和复测

本地9个测试可执行文件、31条PASS，包含CSV原始0x8100状态、两种编译拓扑、PVD真实阻止启动、监测配置被清除、SR2=0失败证据保留，以及真实应用在该状态下完成VREFINT测量/后续流程。原供电不足、非法工厂值和ADC硬件超时测试继续通过，未通过关闭后续验证来消除故障。

新构建写入独立`release/supply-topology-20261230`，未覆盖0.1.5产物，未改.ioc或生成区。本机没有板卡/调试器，未烧写；PVM4持续置位的物理原因仍待硬件证据。

以后复测先确认`g_firmware_version="0.1.6-supply-topology"`，关注`s_power.cr2/status_gate_mask/blocking_flags/config_valid`。正常应离开startup_stage=0并开始增加`s_adc.calibrations/diagnostic_groups`，接着得到非零VDDA读数。若仍bit21，区分PVD/配置未通过与实测电压不合格；若ADC自身超时，检查`s_adc.failure_stage`并实际测MCU pin5的VDDA对地电压，不能继续假设只是门控问题。
