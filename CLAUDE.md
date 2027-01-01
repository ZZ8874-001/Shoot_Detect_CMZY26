# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project overview

Bare-metal STM32L432KBU6 IR detector firmware (Cortex-M4F, UFQFPN32, 128 KiB Flash, 48+16 KiB SRAM). CubeMX 6.18.1 / FW_L4 V1.18.2 generates Core/Drivers from `Shoot_Detect_CMZY26.ioc`. The hardware driver foundation now exists in `App/`: ADC streaming, hardware timebase/pulses, DAC/comparator, PWM, raw CAN, maintenance diagnostics and debug controls. Detection/speed algorithms remain future work; optical calibration control and transactional Flash are now implemented. Software tests/build pass; hardware measurements are still pending.

The ADC fix introduced in `0.1.1-adc-read-retry` addresses software read drops with zero ADC/DMA/clock errors. ADC view validation returns explicit BUSY versus EXPIRED; never advance the consumer on BUSY. Use `AdcStream_ValidateView()`, not the legacy bool query, when deciding whether to discard. See `Docs/ADC_Drop_Investigation_20261228.md`. Preserve `dbgwatch/` CSV evidence and existing build/debug configuration.

Current firmware is `0.5.1-local-decay`. Normal boot performs dark and illuminated static calibration with step illumination to100%, then automatically runs the normal ADC stream in READY. No automatic directional tau job or PWM ramp. Init rejects optical calibration/recalibration/SAVE requests; queries/safety cancel remain available. Manual command15/CAN START accepts qualified READY or full-light RAW, rechecks current light baseline and uses the same continuous ADC segment for OFF/ON steps, fitting and static revalidation. R2 minimum is0.90. Crossings use each direction's current post-blank bin-mean extrema and run in temporal order after the measured peak; never normalize with fit extrapolation, previous jobs or the other direction. Default tau_spread_percent=0 permits within-response early/late differences;10..40 explicitly requests a strict gate. Amplitude/noise, residual, clipping, continuity, range and terminal stability gates remain. Explicit failures retain bit25/fault LED; unrequested tau is optional and excluded from startup pending. Command16/CAN SAVE is explicit empty-tube maintenance, may pause sampling, commits dual-copy Flash then fully reinitializes/revalidates the stream. No automatic Flash write or flashing hardware from this PC.

Main sampling is ADC1 CH5 differential (PA0 reference minus PA1 TIA); raw offset-binary zero is near 2048. Preserve user-generated OPAMP Follower PA0->PA3; it does not amplify the differential stream, and COMP2 observes only that reference follower. Keep four hardware ADCAL operations at normal boot (two single-ended, two differential). Diagnostics use 32 valid groups, 247.5 cycles and first-group/gap discard; the ordinary maintenance path still disables emission. Explicit `AdcStream_DiagnosticRequestIlluminated` is allowed only while stopped, supply/front end qualified and emitter actually enabled; `StartIlluminated` preserves a deliberately enabled light during arming. Do not replace these paths with a generic suppression of output shutdown.

StartupCal has one bounded working window and independent retained dark/light results. Both phases require five stable low-rate frames and ten continuous windows (>=100000 samples), use separate 30 s budgets, and validate common mode within VDDA/2 +/-180 mV and raw pin/difference clipping. Both ADC factors must be calibrated before core readiness. Results carry phase, emitter state/period/high, source segment, power/config/ADC generations, sampling configuration, Q16 baseline/variance and Q8 RMS. `dark_cal_done` means this workflow saved a dark result; `dark_cal_valid` becomes zero after light turns on. Final `light_cal_valid` is one; `measurement_ready` remains zero until actual detection/speed algorithms exist. Manual configuration, stop, maintenance, cancel, errors or power changes revoke current validity. Recovery never assumes an empty tube or re-enables emission automatically; command13 arg0=1 while emitter off repeats the whole dark/light sequence.

Temporary debug telemetry was removed: no periodic OPAMP CSR mirrors/decoding, large ADC pre-cleanup register snapshots, power CR2/SR2/gate mirrors/first snapshots, MX/CAN register dumps, or per-channel diagnostic timestamps. Keep compact named module structures, operational error reasons/stages/history, counters and real-time difference voltage. The temporary analog bypass macro/make option has been removed and stale options fail explicitly; do not silently resurrect it or weaken analog checks. Do not modify old CSVs, Ozone configuration or prior releases to disguise removed fields. New code is validated locally, not on connected hardware. See `Docs/Startup_Sequence_Audit.md`, `Docs/Driver_Bringup.md` and the generated initialization SVG/PNG.

This board supplies VDDA from VDD through L9: BOARD_VDDA_INDEPENDENT=0 uses PVD without requiring PVM4, while independent VDDA variants additionally require PVM4. Monitor configuration is still verified internally; the minimum gate does not replace real VREFINT qualification. ADC recovery resets ADC1 alone, preserving unrelated DMA/DAC resources. DAC is enabled once in normal operation, with a real settling check and bounded initialization retry. A DAC failure leaves only RAW troubleshooting, never automatic illumination or a valid baseline.

CAN start is asynchronous: Init returns acceptance, Service checks INAK/SLAK and enables HAL notifications when synchronized; use `CanRaw_IsReady()` before expecting I/O. A 1 s timeout records compact `s_can.failure_stage/failure_error`, dynamic communication bit17 clears on late readiness while history remains; it cannot block local dark readiness or cause local fatal blinking. Do not reintroduce a blocking HAL_CAN_Start or permanently latch transient CAN startup failures. `s_board` captures reset/revision/BOR data before HAL and `s_app.reset_csr` retains the reset flags. Physical cold-start cause still needs register/waveform evidence; see `Docs/CAN_ColdStart_Investigation.md`.

## ADC voltage display precision

0.3.1 fixes premature integer mean truncation in `AdcStream_Consume`: calculate signed microvolts directly from `(sum-zero_code*count)*VDDA/(count*half_span)`, using 64-bit arithmetic and symmetric nearest rounding. `last_mean_q16` exposes fractional mean; legacy `last_mean` stays integer. No ADC/DMA/trigger configuration or calibration fit changes. User confirmed READY with no new stream errors; screenshot approximately 0/-1.6mV matches one-code truncation. Previous >500mV turn-on peak was also from old ADC voltage telemetry, not an independent scope measurement. Large differential transients with one input held near midscale may violate the +/-180mV differential common-mode specification; never infer pin-voltage accuracy solely from in-range ADC codes. See `Docs/ADC_Mean_Voltage_Investigation_20261231.md`. Fit-criterion changes must follow the explicit user decision and be documented separately; do not change generated ADC mode to conceal input limitations.

## Explicit calibration, persistence and stream boundaries

`detect/highpass_cal.*` remains HAL-free and consumes only finalized ADC summaries. Default OFF/ON capture30s each, bounded320 time bins, <=4 fit bins per loop, R2 threshold HPCAL_MIN_R2_PPM=900000. Stages19..22 and25 are manual calibration;23/24 are retired,26/27 handle SAVE stop/write. Commands1..15 retain numbers;13 now only static restart;14 cancels;16 confirms empty-tube maintenance plus permission to pause and saves the current valid pair. CAN0x520 version2 opcodes0x30..0x33 start/cancel/read/save, responses0x521. Preserve old0x20 timestamp probes/0x523..527 events; active maintenance prohibits fake event/pulse publication. Main loop dispatch callback keeps new comm code independent of app/detect headers.

Calibration record ABI688bytes, new payload schema2 for current-extrema crossing semantics, compatible read-only loading of legacy schema1 without reinterpreting its old early/late values. Schema2 requires positive measured early/late values and accepts default zero spread gate; legacy schema1 retains its nonzero strict configuration. The outer storage format remains1; bsp/cal_store uses calibration A pages58..60 [0x0801D000,0x0801E800), B pages61..63 [0x0801E800,0x08020000), leaving settings untouched. Each has independent64-bit STARTED and COMMITTED flags plus sequence/header CRC/payload CRC. Erase/write only inactive slot; commit last after full verification; keep old copy, scan/select/fallback read-only at boot. Always re-erase the target before reuse even if it reads allFF. HAL flash cache handling is retained. cal_flash NMI hook only handles the exact protected data read/address and signals failure; unknown NMIs safely halt, never program from ISR. No mass erase. User controls IOC; only Core NMI USER CODE changes for ECC routing.

SAVE first verifies ADC/trigger/DMA disabled, pulses and emitter off, power/configuration and bounded comm drain; no writes during ADC capture. Firmware may stall on same-bank erase; each maintenance service issues at most one page or doubleword. Afterwards repeat VDDA/formal ADCAL/frontend/low-rate checks, ring reset+readback, trigger checks, DMA arming/selftest and dark/light baselines; never directly return READY or reuse old buffers/epoch. Historical tau is adopted only after this boot's static checks and matching sampling/voltage/reference, clearly marked loaded_from_flash; old backgrounds never substitute new measurements. Preserve the signed full-precision mean voltage fix. See Docs/Calibration_Control_And_Flash.md. Detection/speed/compensation remain future work and measurement_ready stays0.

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
- Linker: application Flash 112 KiB [0x08000000,0x0801C000), settings 4 KiB, calibration A/B each 6 KiB, SRAM1 48 KiB, SRAM2 16 KiB. `.adc_dma` is a 16 KiB NOLOAD buffer in SRAM1. Explicit SAVE writes only calibration A/B. Heap reservation 0x200, stack reservation 0x400; inspect actual margins for new features.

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

- [Docs/Waveform_Recording_Plan.md](Docs/Waveform_Recording_Plan.md): implemented in `0.6.0-waveform-recording`: `AdcStream_SetSamplesObserver()` raw validated slices; HAL-free `detect/waveform_recorder.*` (DC/RMS trigger, 6500-halfword ring, freeze, chunked CRC); `app/recorder_control.*` (`s_recorder` shared mailbox, request CRC/idempotency/conflict, qualification, maintenance BUSY/priority gates, read-only layout table); `tools/recorder_layout.py` generates `recorder_layout.json` from ELF and checks the ≤14,000 B SRAM1 budget (currently 13,912 B); host tool/GUI in `tools/waveform_recorder/`. `s_recorder` is the named observation struct; `measurement_ready` stays 0. Offline build/tests pass; real probe/bench (stage 6) and SMB/hardware measurements remain pending. Preserve current sampling/config.
- `Docs/Hardware_Description.md`: full hardware description (board interconnects, pin tables, power tree, analog front end, emitter driver, `.ioc` config summary, and schematic-vs-`.ioc` discrepancy list). Read this before firmware work — it flags e.g. the CNT_INT_1/2 label swap and the LPTIM1/TIM15 config issues.
- `App/README.md`: layering, callback ownership, interface contracts and CubeMX regeneration checks. `Docs/Driver_Bringup.md`: debug mailbox, grouped watches, current configuration and bench acceptance steps. DAC remains enabled during stream maintenance/fault handling; emitter and pulse outputs go low.
- `Docs/Menuals/`: DS11451 (STM32L432xx datasheet), ES0318 (errata), RM0394 (STM32L4x2 reference manual) — use these for register/peripheral behavior.
- `Docs/Schems/`: board schematics PDFs — `SCH_SHOOT_clasic_82` is the receiver board (MCU, photodiode TIA, CAN), `SCH_Schem_SHOOT_bin_080` is the emitter board (LM3405 IR LED driver); the two connect via a 4-pin cable (DIM signal + 5V×2 + GND).
- `TIA_sim.asc` / `.log` / `.raw` / `.op.raw`: an LTspice simulation of the analog transimpedance-amplifier front end (ADA4622 op-amps). Analog reference only — not part of the firmware build.
