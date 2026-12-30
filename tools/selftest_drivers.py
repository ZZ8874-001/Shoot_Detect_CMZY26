"""Compile and execute the real portable/driver code with a narrow hardware shim."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(command):
    subprocess.run(command, cwd=ROOT, check=True)


def main():
    compiler = shutil.which("gcc")
    if not compiler:
        raise SystemExit("Host gcc is required")
    with tempfile.TemporaryDirectory(prefix="shoot-driver-test-") as temporary:
        suffix = ".exe" if os.name == "nt" else ""
        flags = [compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                 "-IApp", "-IApp/bsp", "-IApp/comm", "-IApp/app", "-IApp/detect", "-ICore/Inc",
                 "-IDrivers/STM32L4xx_HAL_Driver/Inc"]
        logic = str(Path(temporary) / ("logic" + suffix))
        run(flags + ["App/bsp/driver_logic.c", "tools/tests/driver_logic_test.c", "-o", logic])
        run([logic])
        calibration = str(Path(temporary) / ("calibration" + suffix))
        run(flags + ["App/startup_config.c", "App/detect/startup_cal.c", "tools/tests/startup_cal_test.c", "-o", calibration])
        run([calibration])
        for independent in (0, 1):
            power = str(Path(temporary) / (f"power_topology_{independent}" + suffix))
            run(flags + [f"-DBOARD_VDDA_INDEPENDENT={independent}", "-include", "tools/tests/mock_hal.h",
                         "App/bsp/power_monitor.c", "tools/tests/power_topology_test.c", "-o", power])
            run([power])
        hardware = str(Path(temporary) / ("hardware" + suffix))
        runtime = ["App/bsp/driver_logic.c", "App/bsp/sample_clock.c", "App/bsp/adc_stream.c",
                   "App/bsp/analog_out.c", "App/bsp/emitter_pwm.c", "App/bsp/power_monitor.c",
                   "App/comm/can_raw.c", "App/startup_config.c", "App/detect/startup_cal.c",
                   "App/app/main_app.c", "tools/tests/mock_runtime.c"]
        sources = runtime + ["tools/tests/driver_hardware_test.c"]
        run(flags + ["-DDRIVER_TEST_CLOCK_READ_HOOK", "-include", "tools/tests/mock_hal.h"] + sources + ["-o", hardware])
        run([hardware])
        for scenario in ("cal_timeout", "diff_cal_timeout", "ready_timeout", "stop_timeout", "disable_timeout", "bad_clock", "diag_gap"):
            run([hardware, scenario])
        for name, sources in [
            ("board_boot", ["App/bsp/board_boot.c", "tools/tests/board_boot_test.c"]),
            ("pulse", ["App/bsp/driver_logic.c", "App/bsp/pulse_out.c", "tools/tests/pulse_hardware_test.c"]),
            ("can", ["App/comm/can_raw.c", "tools/tests/can_hardware_test.c"]),
            ("app_startup", runtime + ["tools/tests/app_startup_test.c"]),
        ]:
            executable = str(Path(temporary) / (name + suffix))
            run(flags + ["-include", "tools/tests/mock_hal.h"] + sources + ["-o", executable])
            run([executable])
            if name == "app_startup":
                for scenario in ("pvm_snapshot", "filter_failure", "notify_failure", "can_mx_failure", "optional_faults",
                                 "power_late", "clock_late", "vdda_ramp", "factory_invalid", "low_noise", "unused_ch8",
                                 "clipping_timeout", "reference_timeout", "common_mode_timeout", "common_mode_low", "boot_drop", "boot_rate",
                                 "early_diagnostic", "wrap"):
                    run([executable, scenario])
        bypass = str(Path(temporary) / ("analog_bypass" + suffix))
        run(flags + ["-DAPP_ANALOG_CHECK_BYPASS=1", "-include", "tools/tests/mock_hal.h"] +
            runtime + ["tools/tests/analog_bypass_test.c", "-o", bypass])
        for scenario in ("normal", "csv_common", "reference", "input_clip", "diff_clip", "power_wait",
                         "vdda_invalid", "clock_missing", "config_invalid", "diagnostic_failure",
                         "boot_drop", "adc_error", "maintenance"):
            run([bypass, scenario])


if __name__ == "__main__":
    main()
