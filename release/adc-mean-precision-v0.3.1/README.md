# 0.3.1-adc-mean-precision

修复READY中`s_adc.last_diff_uv`先截断整数均值，导致零附近显示0/约−1.6mV两档的问题。用户确认截图时为阶段18、ADC四项错误不增长；CSV供电3306mV，一ADC码约1614µV，与截图吻合。详见[调查与原始证据](../../Docs/ADC_Mean_Voltage_Investigation_20261231.md)。

## 内容与加载

- `Shoot_Detect_CMZY26.hex`：烧录镜像，应用地址0x08000000。
- `artifacts/Shoot_Detect_CMZY26.elf`：同版Ozone符号；`artifacts/Shoot_Detect_CMZY26.bin`：二进制镜像。
- `SHA256SUMS`：三种镜像及本说明校验；`SOURCE_SHA256SUMS`：关键源码、配置、测试及文档快照。
- `.build/`全部Git忽略；MAP/O/D/LST和测试日志等不作为发布文件。

未烧板。加载后检查 `g_firmware_version="0.3.1-adc-mean-precision"`，使用本版ELF；不要继续使用旧固件的绝对变量地址。旧CSV、Ozone配置和旧release保持原样。可用PowerShell `Get-FileHash -Algorithm SHA256 <文件>`逐项核对清单。

## 变更与观察

电压直接从完整统计总和换算：`round_signed((sum−2048×count)×VDDA_mV×1000/(count×2048))`，使用64位有符号中间值、正负对称舍入到µV。窗口均值增加`s_adc.last_mean_q16`，除65536得到带小数的ADC码；旧`last_mean`仍是整数口径。

VDDA=3306mV时，2048−1/256码和2048+1/256码现在分别约−6/+6µV，旧显示分别为−1614/0µV。真实噪声和窗口均值起伏仍会显示，没有增加滤波或零点钳位。`last_diff_uv`是至少256点、约2.56ms的最近窗口均值；峰值应看同窗`last_min/last_max`，全段校准极值看`s_hpcal.forward/reverse.minimum/maximum`。

ADC/DMA/触发、`.ioc`和生成代码未改，原始样本与提供给StartupCal/HpCal的完整统计摘要未改，双向拟合算法及门限未改。正常流程仍完成暗场、有光、双向响应和最终有光复核，保持100%发射；命令1…15、DAC常开、CAN独立策略不变。

## 点亮峰值与τ结果边界

用户报告之前点亮时超过500mV，确认来自旧固件的`last_diff_uv`，不是示波器独立测量。本次CSV正向最大码2768、反向最小码1419，名义换算约+1.16V/−1.02V，说明仍记录到大码值瞬态。不能把READY数秒后的窗口均值与点亮瞬间的峰值直接比较；整数截断最多约一ADC码，无法解释500mV级信号消失。

差分输入的动态共模仍须核验：DS11451表63要求中点±180mV，若PA0固定在中点、PA1单边变化500mV，共模移动250mV，超过该范围。码值未削顶不能保证线性，超范围时也不能把名义换算视为精确引脚电压。同步观察PA0/PA1才能确认实际情况；本版不隐藏此限制或自动修改ADC模式。

CSV两方向reason=9，R²分别0.936152/0.908040，低于0.98；53.259/56.823ms仅为失败候选，不能用于DSP。显示修正不会把失败标成通过。

## 验证

- 配置只读检查通过：CH5差分、12.5周期、OPAMP Follower。
- 12个宿主可执行文件、72条PASS；新增真实驱动回归覆盖±1/256码、±半码、零均值、±半µV舍入、满量程、319点窗口和原始摘要不变，保留所有启动/双向拟合/故障恢复回归。
- 17个App/Common源通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；全新独立目录完整构建零警告。
- text=54297、data=552、bss=27352字节；Flash加载末址0x0800D648，低于保留区0x0801C000。
- DMA环0x20000228+16384；SRAM1计入链接预留后末址0x20006D00，余21248字节。

本机无板卡/调试器，未做上板验证。软件测试不能替代动态共模、模拟噪声及实际阶跃波形测量。后续上板应先核对READY时的Q16均值与微伏显示对应，再同步记录开关光和PA0/PA1波形验证τ测量条件。

HEX SHA256：`51fedaa994da14d5a67768ccdf35d4ca3d0cf89be5334626548d372e7f7b4183`
