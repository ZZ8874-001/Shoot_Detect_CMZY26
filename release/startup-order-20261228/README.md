# 0.1.4-startup-order

**发布路径整理：** HEX在本版本目录，BIN/ELF在`artifacts/`；MAP和其它构建文件在被Git忽略的`.build/`。下列命令为该版历史构建记录，后续使用[发布约定](../README.md)中的全新目录与打包脚本。固件镜像内容不变，`SHA256SUMS`已按新路径更新，仅覆盖发布镜像和说明。

统一板级上电、必要硬件就绪、ADC硬件校准和采样自检的顺序。目录沿用本轮调试批次日期；实际编译日期/时间以镜像内 `g_firmware_build` 为准。

## 行为

- 先安全输出、配置检查并非阻塞等待2 s，再启动DAC、OPAMP/ADC稳压器、CAN同步及外部计数时钟探测。
- DAC建立、前端建立、100 kHz计数速率及CAN同步全部通过后才启动ADC校准；各ADC恢复路径也重新等待模拟建立和校准前时钟探测。
- 校准完成后留1 µs保护，等ADRDY，再装DMA、启动定时器。当前段20 ms采样速率及错误增量检查通过后才允许显式启用输出。
- 维护、停止、恢复或段变化撤销旧通过结果。DAC初始化一次后保持开启，PWM、脉冲、比较器默认关闭。
- 板级硬件等待超时2 s置bit21(0x200000)，记录待就绪位并继续观察；CAN同步超时1 s仍为bit17(0x20000)。迟到就绪恢复当前启动，历史故障保留。

## 文件与验证

`Shoot_Detect_CMZY26.hex; artifacts/Shoot_Detect_CMZY26.{bin,elf}`；`SHA256SUMS`为这四个文件的SHA-256。ELF含符号与调试信息，BIN加载地址为0x08000000。无持久化数据写入。

构建命令：

```powershell
make -s -j8 BUILD_DIR=release/startup-order-20261228/.build
py -3 tools/check_driver_build.py release/startup-order-20261228/artifacts/Shoot_Detect_CMZY26.elf
py -3 tools/selftest_drivers.py
```

结果：宿主5个测试程序、15个PASS；App全部C文件额外通过ARM GCC的`-Wall -Wextra -Wshadow -Werror`语法检查；完整构建零编译警告。覆盖慢上电、CAN迟到、DAC/前端迟到、缺时钟/错误速率、超时/恢复、时基回绕、恢复前稳压器建立、自检新增丢样/错误速率以及维护/段变化撤销READY。

| 检查 | 结果 |
|---|---|
| text / data / bss | 33,260 / 272 / 20,216 字节 |
| 所有Flash装载节末址 | 0x08008300 < 预留设置区0x0801C000 |
| ADC DMA环 | SRAM1 0x20000110，16,384字节NOLOAD |
| SRAM1预留末址/剩余 | 0x20005008 / 28,664字节，已计入链接脚本堆栈预留 |

## 上板判别

本次未烧写。用户烧写ELF/HEX后，在调试器确认`g_firmware_version="0.1.4-startup-order"`，继续使用`s_app/s_adc/s_can`整结构Watch。

正常：2 s保护后逐步完成硬件门控，`s_app.ready_mask=0x1F`、`pending_mask=0`，随后`boot_status=1`、`startup_stage=4`。`s_app.startup_elapsed_ms`为首次READY用时。PA8/PA9/PA6在未显式请求输出前应保持低，DAC启用后保持开启。

等待时查看`pending_mask`：0x01电源保护、0x02 DAC、0x04前端、0x08外部计数时钟、0x10 CAN。超时查看`timeout_mask`和`s_can.failure_*`；ADC恢复失败可查看`s_adc.failure_stage`：1模拟建立、2探测时钟、3校准/保护、4使能/ADRDY、5 DMA、6运行。

断电冷启动与NRST分别重复20次，再与软件复位对比。需要外部电源/VREF/TIA/PA11/20 MHz波形确认实际建立时间；2 s是依据标称235 ms参考RC设置的可配置裕量，不证明背景伺服、空管或光学校准完成。详细调查与测试条件见[初始化时序检查](../../Docs/Startup_Sequence_Audit.md)。

未修改.ioc/生成初始化，保留用户Ozone配置、原CSV和根build。检测算法、空管基线自动标定、CAN业务协议及Flash持久化仍未实现。
