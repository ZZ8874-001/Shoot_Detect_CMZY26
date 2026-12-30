# 驱动指标结构整理构建

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

固件版本：`0.1.2-grouped-metrics`。同一模块的运行观测量分别集中在`volatile adc_stream_metrics_t s_adc`、`pulse_out_metrics_t s_pulse`、`can_raw_metrics_t s_can`、`analog_out_metrics_t s_analog`、`emitter_pwm_metrics_t s_emitter`和`main_app_metrics_t s_app`。所有模块内部可变状态也聚合于对应的命名私有结构；HAL句柄名称保持原样，以兼容CubeMX回调。

DMA缓冲仍保留在单独16 KiB的SRAM1 NOLOAD节。`SD_dbg.jdebug.user`的Watch/Data Sampling表达式已同步为` s_adc.read_dropped`等结构成员；归档的旧Ozone CSV保持原样，不应用新布局解读旧地址。

验证：4组自测通过；App严格语法编译通过；完整GCC构建无警告；应用Flash末址`0x08007880`低于设置区`0x0801C000`；DMA环位于`0x200000F8–0x200040F8`，SRAM1剩余28,856字节。此版本尚未烧板。

```powershell
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/metric-structs-20261228/.build
py -3 tools/check_driver_build.py release/metric-structs-20261228/artifacts/Shoot_Detect_CMZY26.elf
```
