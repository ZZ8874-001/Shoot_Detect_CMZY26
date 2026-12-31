# 0.3.0-highpass-cal

用户已验证前版静态自校准通过、ADC数据正常。本版在既有启动有光静态标定后自动测量关光/开光恢复时间常数，最终恢复100%发射并重新确认有光静态基线。没有修改 `.ioc` / 生成代码，没有烧写板卡，没有Flash写入或DSP补偿/检测算法。

## 文件与加载

- `Shoot_Detect_CMZY26.hex`：烧录镜像，应用地址0x08000000。
- `artifacts/Shoot_Detect_CMZY26.elf`：Ozone加载的同版符号；`artifacts/Shoot_Detect_CMZY26.bin`：同版二进制镜像。
- `SHA256SUMS`：上述三种镜像及本说明校验；`SOURCE_SHA256SUMS`：当前关键源码/配置/测试/文档快照校验。
- `.build/`：全部Git忽略；含MAP/O/D/LST、自测日志等中间产物，不是发布文件。

不提供自动烧板操作。台架加载后核对 `g_firmware_version="0.3.0-highpass-cal"`，使用配套ELF，保留原CSV与调试器配置。可在PowerShell用 `Get-FileHash -Algorithm SHA256 <文件>` 与清单逐项比较。

## 行为与调试

初始暗场/有光流程不变：ADC单端及差分各粗/正式校准一次，正常共4次ADCAL；CH5差分100 kS/s、4x右移2、DMA2_CH3循环8192半字、OPAMP Follower、DAC常开、CAN可离线。

新增阶段：`19关光响应→20暗场复核→21开光响应→22有光复核→18 READY`。默认每方向固定记录30 s，在同一连续采样段内拟合，不切换ADC通道/重启DMA；典型新增约62 s加拟合时间。统计和所有硬件控制在主循环非阻塞推进。

查看：

| 字段 | 正常结果 |
|---|---|
| `s_hpcal.forward.tau_us` | 开光正向时间常数，µs |
| `s_hpcal.reverse.tau_us` | 关光反向时间常数，µs |
| `s_hpcal.valid / fitted_mask` | 1 / 3；必须整对有效，不能只看最后方向完成 |
| 两方向 `reason / r2_ppm / fit_rms_q8` | reason=0；模型质量合格；R²除1e6、残差除256为ADC码 |
| `s_app.highpass_cal_valid / light_cal_valid / measurement_ready` | 1 / 1 / 0 |
| `s_app.ready_mask / pending_mask` | 0x7FF / 0 |
| `s_emitter.enabled / period_us / high_us` | 1 / 1000 / 1000，PA6持续高 |
| `s_adc.segment / calibrations` | 正常2 / 4；新增流程不切段或重做ADCAL |

命令15 `arg0=1`：在READY且有光静态有效时确认空管、显式重测，取`s_hpcal_config`快照。命令14取消并关光转RAW；原1…14编号保留。改变光源、配置、段、供电或ADC代次撤销当前有效性；各方向保留带任务编号的历史结果。

默认搜索10 ms…5 s，拒绝靠近边界5%的结果，实际合格范围约10.5 ms…4.75 s。检查削顶、连续性、幅度/噪声、加权R²、残差、两个半衰区间一致性及≥6τ末态。使用带自由偏置B的指数模型、精确离散桶均值；私有状态≤5120字节、最多320桶、每次只处理4个拟合桶。

单纯无响应/量程/模型失败记 `APP_FAULT_HIGHPASS=0x02000000`，仍尝试恢复100%有光状态和静态基线；静态复核合格则继续采样、参数未标定。电气/采样/输出故障和显式取消安全退出；最终静态复核失败关闭发射转RAW。完整原因表和台架步骤见[双向标定说明](../../Docs/Highpass_Calibration.md)。

## 验证

- 只读 `.ioc`/生成ADC5差分/Follower一致性检查通过。
- `tools/selftest_drivers.py`：12个宿主可执行文件，71条PASS。包括原始启动/驱动回归、真实估计器合成信号、15个双向编排场景，覆盖80/120 ms非对称响应、重测、各阶段取消、模型/削顶/供电/停钟/输出/最终基线失败及不切段。
- 17个App/Common源通过ARM GCC `-Wall -Wextra -Wshadow -Werror`；独立目录完整构建零警告。
- text=54051、data=552、bss=27352字节；Flash加载末址0x0800D550，低于保留区0x0801C000。
- 16 KiB DMA环位于0x20000228；SRAM1计入链接预留后末址0x20006D00，剩21248字节。HpCal私有状态4360字节，观测456字节，配置32字节。
- 本地生成并目视检查[初始化图](../../Docs/Images/Initialization_Timing.png)和[双向示意图](../../Docs/Images/Highpass_Calibration.png)。示意曲线是合成数据，不是板端实测。

## 限制与验收

本机未连接板卡/调试器。默认范围和质量阈值尚需台架验证，不能把软件模拟通过当成实板参数已取得。需要观察PA6、PA0/PA1、TIA及模拟供电，检查瞬时共模和削顶、最坏循环耗时及DMA错误增量。关光/开光全跨度响应可能因Q1单向伺服而非一阶；不合格时保留失败，不伪造有效τ。

本版结果是当前光照跨度/工作点的等效恢复极点；`corner_millihz`与Q31系数不是完整模拟高通传递函数的认证。尚未实现小信号光学增益、零点/多极点辨识或DSP逆补偿，`measurement_ready=0`。

复现构建：使用新的未发布目录，依次运行 `py -3 tools/check_adc_configuration.py`、`py -3 tools/selftest_drivers.py`、`make -s -j8 BUILD_DIR=<独立目录>`、`py -3 tools/check_driver_build.py <elf>`，再用`tools/package_release.py`发布。不要覆盖旧版本或根build。

HEX SHA256：`013b7f6b87beed713c45c827cd22bbe472b948334c49deda586f396af3f0b426`
