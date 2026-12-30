# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project overview

Bare-metal STM32L432KBU6 IR detector firmware (Cortex-M4F, UFQFPN32, 128 KiB Flash, 48+16 KiB SRAM). CubeMX 6.18.1 / FW_L4 V1.18.2 generates Core/Drivers from `Shoot_Detect_CMZY26.ioc`. The hardware driver foundation now exists in `App/`: ADC streaming, hardware timebase/pulses, DAC/comparator, PWM, raw CAN, maintenance diagnostics and debug controls. Detection/speed algorithms, CAN business protocol and Flash persistence remain future work. Software tests/build pass; hardware measurements are still pending.

The ADC fix introduced in `0.1.1-adc-read-retry` addresses software read drops with zero ADC/DMA/clock errors. ADC view validation returns explicit BUSY versus EXPIRED; never advance the consumer on BUSY. Use `AdcStream_ValidateView()`, not the legacy bool query, when deciding whether to discard. See `Docs/ADC_Drop_Investigation_20261228.md`. Preserve `dbgwatch/` CSV evidence and existing build/debug configuration.

Current firmware is `0.1.9-analog-check` (default) or `0.1.9-analog-bypass`. `APP_ANALOG_CHECK_BYPASS` in `startup_config.h` defaults to 0; `ANALOG_CHECK_BYPASS=1` in app.mk overrides it for an independent build. When enabled, one valid low-rate frame records reference/input/differential/common-mode/stability failures, then clock probe, DMA and stream selftest still run before RAW. Never set analog_ready or dark_cal_valid for this bypass; do not bypass measured VDDA, generated configuration, ADC hardware waits, clock or DMA/continuity errors. Four fields in s_app expose enabled/active/current/latched evidence; see `Docs/Analog_Check_Bypass.md`. Main acquisition is CH5 differential (PA0 reference minus PA1 TIA), preserving raw offset-binary codes with zero near 2048. Retain the user-generated OPAMP Follower PA0 to PA3; CH8 is excluded from streaming and automatic startup checks. See `Docs/ADC5_Differential_Alignment.md`. Both single-ended and differential ADC calibration factors are required: each coarse/formal round calibrates both, normally four ADCAL operations total. Version 0.1.7 introduced OPAMP CSR readback, valid diagnostic channel masks/timestamps and pre-cleanup first ADC fault evidence. See `Docs/OPAMP_Input_Routing_Investigation.md`. This board supplies VDDA from VDD through L9: `BOARD_VDDA_INDEPENDENT=0` uses the PVD minimum gate, disables PVM4, and still requires real VREFINT-qualified voltage before enabling the front end or accepting calibration. Only an independent-VDDA build (`=1`) requires PVM4. Read back monitor configuration; a zero status with monitoring disabled cannot establish readiness. See `Docs/Power_Gate_Investigation_20261230.md`: the 0x8100 snapshot proves PVM blocking, not physical reference failure. Remove the old global 2 s guard and CAN dependency: minimum power gate → ADC core calibration → VREFINT/CH0 supply measurement → formal calibration/verification → OPAMP/DAC and low-rate front-end checks → two external-clock windows → CH5 differential DMA → 20 ms stream selftest → pure-integer dark baseline/noise calibration. Boot assumes an empty tube by explicit user convention; emitter stays off. CAN offline is allowed. `hardware_ready`, `analog_ready`, `dark_cal_valid`, `measurement_ready` are distinct; measurement_ready is always 0 until future illuminated detection work. See `Docs/Startup_Sequence_Audit.md` and the local SVG/PNG diagram in `Docs/Images/`.

New modules: `bsp/board_boot` captures early GPIO/reset/revision/BOR and MX-stage evidence (only CAN MX failure can return); `bsp/power_monitor` separates topology-specific minimum supply from VREFINT-qualified VDDA; `detect/startup_cal` consumes validated statistics with no HAL or CAN dependency. ADC Init/CoreReady is separate from Start. Ordinary diagnostics use 32 valid groups: retain single-ended CH5/6/8 and VREFINT mask8, append differential CH5 at index4/mask16. Automatic checks use mask27 (no CH8), verify common mode within VDDA/2 ±180 mV, and never repeat hardware calibration. Clear CH5 differential mode before converting CH6 independently and restore CH5 differential before streaming. True recovery resets only ADC1, leaves other DMA channels/DAC intact. Do not restore global waits or use analog/DSP time constants as ADC calibration prerequisites.

`StartupCal` only commits after a shared 30 s low-rate-check/calibration budget and final context checks; successful results do not expire at 30 s. It stores Q16 baseline/variance and Q8 RMS, reports measured noise without an unvalidated absolute noise limit. Maintenance/stop/fault/emitter changes revoke validity; explicit command13 requires empty confirmation to retry, command14 cancels into raw acquisition when electrically possible. Defaults/validation are in `App/startup_config.*`. This session has no connected board/debugger: all new validation is local compilation and mocked registers, never hardware evidence.

CAN start is asynchronous: Init returns acceptance, Service checks INAK/SLAK and enables HAL notifications when synchronized; use `CanRaw_IsReady()` before expecting I/O. A 1 s timeout records `s_can.failure_*`, dynamic communication bit17 clears on late readiness while history remains; it cannot block local dark readiness or cause local fatal blinking. Do not reintroduce a blocking HAL_CAN_Start or permanently latch transient CAN startup failures. `s_board` captures reset/revision/BOR data before HAL and `s_app.reset_csr` retains the reset flags. Physical cold-start cause still needs register/waveform evidence; see `Docs/CAN_ColdStart_Investigation.md`.

## Build

Requires `arm-none-eabi-gcc` and `make` on `PATH` (override toolchain dir with `make GCC_PATH=/path/to/bin`).

```sh
make            # builds build/Shoot_Detect_CMZY26.{elf,hex,bin}
make -j8
make clean
```

- Run `py -3 tools/check_adc_configuration.py` to reject mismatches between .ioc and generated ADC rank before release. Run `py -3 tools/selftest_drivers.py` for portable logic and actual drivers with mocked hardware boundaries. Build with zero warnings and run `py -3 tools/check_driver_build.py <elf>` to verify all Flash load sections and SRAM1 DMA placement. Use an independent BUILD_DIR; preserve existing root build artifacts. No flash/debug automation is provided.
- Release layout: build in `release/<version>/.build[/<variant>]` (entire directory ignored), place HEX in the version/variant output directory and BIN/ELF in its `artifacts/` subdirectory. Publish with `py -3 tools/package_release.py <build-dir> <output-dir>` after validation; it copies only HEX/BIN/ELF and refuses to overwrite different published images. MAP/O/D/LST and other build products stay ignored. Markdown release notes and SHA256 manifests remain tracked. See `release/README.md`. Existing releases were reorganized without changing firmware bytes; do not use old firmware/ paths for new builds.
- Build flags: `-Og`, `-g -gdwarf-2`, `-Wall`, `-mfpu=fpv4-sp-d16 -mfloat-abi=hard`, `-specs=nano.specs`, `-Wl,--gc-sections`. Defined macros: `USE_HAL_DRIVER`, `STM32L432xx`.
- `compile_commands.json` is clangd indexing; regenerate with `py -3 tools/update_compile_commands.py` after source/flag changes.
- Register hand-written C files explicitly in `app.mk`; restore `-include app.mk` after C_INCLUDES and before CFLAGS/OBJECTS when regenerating CubeMX. Basenames must be globally unique.

## CubeMX code-generation rules

- `Shoot_Detect_CMZY26.ioc` is the source of truth for pin/peripheral configuration. Peripheral setup should be changed in CubeMX and regenerated rather than hand-edited.
- The user manages `.ioc` changes and regeneration. Do not silently rewrite `.ioc` or edit generated initialization outside USER CODE blocks. Check runtime configuration via `Board_CheckConfiguration()` before arming acquisition. Put all new drivers in `App/` and keep callback ownership in `App/README.md`.
- If `.ioc`, generated initialization and the requested configuration disagree, report the exact missing change and stop dependent validation/release until the user corrects and regenerates it. Never add USER CODE overrides or runtime fallback to hide a missed CubeMX setting. Normal diagnostic channel switching and restoration are deliberate driver operations, not configuration repair.
- `KeepUserCode=true`: hand-written code must stay inside `/* USER CODE BEGIN X */ ... /* USER CODE END X */` blocks, otherwise CubeMX regeneration deletes it. This applies to `Core/Src/main.c`, `Core/Inc/main.h`, `Core/Src/stm32l4xx_it.c`, `Core/Src/stm32l4xx_hal_msp.c`.
- Generated code that is overwritten on regeneration: `MX_*_Init()` / `SystemClock_Config()` in `main.c`, `MX_GPIO_Init`, all of `stm32l4xx_hal_msp.c` (pin AF/analog config, peripheral clocks, DMA init, NVIC), `stm32l4xx_hal_timebase_tim.c`, `Makefile`, `Drivers/`. Put additions into USER CODE sections or new files.
- Enabled HAL modules (`Core/Inc/stm32l4xx_hal_conf.h`): ADC, CAN, COMP, DAC, LPTIM, OPAMP, TIM, GPIO, EXTI, DMA, RCC, FLASH, PWR, CORTEX. (I2C/UART/SPI sources are in the Makefile but not enabled in HAL config.)
- New peripheral IRQs: the handler stub must be added to `Core/Src/stm32l4xx_it.c` (inside USER CODE block) since CubeMX only generates IRQs that are enabled in the `.ioc`.

## System configuration

- Clock: HSI16 /1 *10 /2 produces SYSCLK/HCLK/PCLK1/PCLK2=80 MHz. ADC uses synchronous HCLK /2=40 MHz; async selector is SYSCLK and PLLSAI1 is unused.
- HAL timebase is TIM7 at 1 kHz (`stm32l4xx_hal_timebase_tim.c`), not SysTick — `SysTick_Handler` is empty. `HAL_IncTick()` is called from `HAL_TIM_PeriodElapsedCallback` in `main.c` when `htim->Instance == TIM7` (inside a USER CODE block; additions to that callback go in the `USER CODE BEGIN Callback 1` block).
- Runtime IRQ priorities: TIM1_CC=0, ADC DMA2_CH3=1, pulse DMA1_CH2/3=2, ADC1=2, CAN_RX0=5, CAN_SCE=6, TIM7=15. No timer-overflow IRQ. TIM6_DAC is disabled at runtime; reserved DAC/TIM16 DMA handles are not started.
- Linker: application Flash 112 KiB [0x08000000,0x0801C000), settings 4 KiB, calibration 12 KiB, SRAM1 48 KiB, SRAM2 16 KiB. `.adc_dma` is a 16 KiB NOLOAD buffer in SRAM1. No persistence writes yet. Heap reservation 0x200, stack reservation 0x400; inspect actual margins for new features.

## Hardware / firmware signal chain

The peripherals form a hardware-timed IR detection chain (edge sources are defined by pin labels in `Core/Inc/main.h`):

| Function | Pins | Peripheral config |
|---|---|---|
| IR receiver front-end | PA0 `ADC_IR_RX_NN`, PA1 `ADC_IR_RX_NP` → PA3 `IR_RX_OUT` | ADC1 CH5 differential: PA0 positive, PA1 negative; OPAMP1 Follower independently buffers PA0 to PA3 |
| Threshold comparator | PA3 → COMP2 | COMP2 non-inverting input = PA3, inverting input = DAC1 CH1 (DAC1 internal-only, trigger none); high-speed mode |
| ADC sampling | PA0/PA1 / ADC1 CH5 differential | 12-bit, 4x oversampling / right shift 2, single trigger per group; TIM2_TRGO; DMA2_CH3 request0, circular 8192 halfwords |
| Emitter dimming | PA6 `DIM_TIM16_CH1` | TIM16 CH1 PWM, PSC79, buffered ARR/CCR updates, explicitly enabled and off by default |
| Sample trigger/reference | PB3 `TIM2_CH2_BASE_OUT`, ADC on TRGO | TIM2 ETR2 from PA15, ETPS/2, filter0, PSC0, ARR99, CCR2=50, TRGO Update, 100 kHz |
| Timebase/pulses | PA8 `CNT_INT1`, PA9 `CNT_INT2` | TIM1 external clock1 via ITR1 counts samples; overflow TRGO drives TIM15 external clock1 ITR0, hardware 32-bit cascade. PA8=exit/CH1, PA9=center/CH2; compare DMA1_CH2/3 request7 reloads falling edges |
| Pulse counter | PB6 `LPTIM1_ETR` | LPTIM1 counts external clock (ULPTIM), Input1 = COMP1, trigger source 0 |
| CAN bus | PA11 CAN1_RX, PA12 CAN1_TX | 1 Mbit/s, prescaler5, BS1=12, BS2=3, SJW=1, automatic retransmission/Bus-Off recovery; raw standard data frames with bounded queues |
| Status LEDs | PB0 `IND_STAT`, PB1 `IND_SHOOT` | GPIO push-pull outputs, init low |

Debug: PA13/PA14 are SWD (Serial Wire); PA15 (JTDI) and PB3 (JTDO-TRACESWO) are repurposed as TIM2_ETR / TIM2_CH2 — SWO trace is unavailable.

OPAMP history: user measured near-rail PA3 in PGA and normal CH8 after switching to Follower. Current main sampling bypasses OPAMP; COMP2 still observes the reference follower, not the differential signal. PGA gain2 is the non-inverting gain setting, not a differential PA0/PA1 transfer coefficient. PA1 is the exposed feedback/filter node in RM0394 Figure125. Do not reuse the withdrawn unity inverted differential formula or assume shorting PA0 to PA1 at 1.65 V must produce midscale. This changes the feedback condition. Keep historical investigation evidence separate from the current differential configuration. See `Docs/OPAMP_Input_Routing_Investigation.md`.

## Docs and other artifacts

- `Docs/Hardware_Description.md`: full hardware description (board interconnects, pin tables, power tree, analog front end, emitter driver, `.ioc` config summary, and schematic-vs-`.ioc` discrepancy list). Read this before firmware work — it flags e.g. the CNT_INT_1/2 label swap and the LPTIM1/TIM15 config issues.
- `App/README.md`: layering, callback ownership, interface contracts and CubeMX regeneration checks. `Docs/Driver_Bringup.md`: debug mailbox, grouped watches, current configuration and bench acceptance steps. DAC remains enabled during stream maintenance/fault handling; emitter and pulse outputs go low.
- `Docs/Menuals/`: DS11451 (STM32L432xx datasheet), ES0318 (errata), RM0394 (STM32L4x2 reference manual) — use these for register/peripheral behavior.
- `Docs/Schems/`: board schematics PDFs — `SCH_SHOOT_clasic_82` is the receiver board (MCU, photodiode TIA, CAN), `SCH_Schem_SHOOT_bin_080` is the emitter board (LM3405 IR LED driver); the two connect via a 4-pin cable (DIM signal + 5V×2 + GND).
- `TIA_sim.asc` / `.log` / `.raw` / `.op.raw`: an LTspice simulation of the analog transimpedance-amplifier front end (ADA4622 op-amps). Analog reference only — not part of the firmware build.
