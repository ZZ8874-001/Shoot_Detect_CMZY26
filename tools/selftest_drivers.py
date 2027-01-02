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
                 "-IApp", "-IApp/bsp", "-IApp/comm", "-IApp/app", "-IApp/detect", "-ICommon", "-ICore/Inc",
                 "-IDrivers/STM32L4xx_HAL_Driver/Inc"]
        logic = str(Path(temporary) / ("logic" + suffix))
        run(flags + ["App/bsp/driver_logic.c", "tools/tests/driver_logic_test.c", "-o", logic])
        run([logic])
        calibration = str(Path(temporary) / ("calibration" + suffix))
        run(flags + ["App/startup_config.c", "App/detect/startup_cal.c", "tools/tests/startup_cal_test.c", "-o", calibration])
        run([calibration])
        highpass = str(Path(temporary) / ("highpass" + suffix))
        run(flags + ["App/detect/highpass_cal.c", "tools/tests/highpass_cal_test.c", "-lm", "-o", highpass])
        run([highpass])
        control = str(Path(temporary) / ("cal_control" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h", "App/comm/cal_control.c",
                     "tools/tests/cal_control_test.c", "-o", control])
        run([control])
        record = str(Path(temporary) / ("cal_record" + suffix))
        run(flags + ["App/detect/highpass_cal.c", "App/detect/calibration_record.c",
                     "tools/tests/calibration_record_test.c", "-lm", "-o", record])
        run([record])
        gate_profile = str(Path(temporary) / ("gate_profile" + suffix))
        run(flags + ["App/detect/gate_profile.c", "App/detect/gate_package.c",
                     "App/detect/gate_profile_store.c", "App/detect/gate_profile_default.c",
                     "App/detect/calibration_record.c", "App/detect/highpass_cal.c",
                     "tools/tests/gate_profile_test.c", "-lm", "-o", gate_profile])
        run([gate_profile])
        gate_detector = str(Path(temporary) / ("gate_detector" + suffix))
        run(flags + ["App/detect/gate_detector.c", "App/detect/gate_profile.c",
                     "App/detect/gate_profile_default.c", "tools/tests/gate_detector_test.c",
                     "-lm", "-o", gate_detector])
        run([gate_detector])
        # 分开编译/链接，trap模式不依赖调试机另行安装libubsan。
        shift_object = str(Path(temporary) / "gate_detector_shift.o")
        shift_test = str(Path(temporary) / ("gate_detector_shift" + suffix))
        run(flags + ["-fsanitize=shift", "-fsanitize-undefined-trap-on-error", "-c",
                     "App/detect/gate_detector.c", "-o", shift_object])
        run(flags + [shift_object, "App/detect/gate_profile.c", "App/detect/gate_profile_default.c",
                     "tools/tests/gate_detector_test.c", "-lm", "-o", shift_test])
        run([shift_test])
        gate_store = str(Path(temporary) / ("gate_store" + suffix))
        run(flags + ["App/bsp/cal_store.c", "App/detect/gate_profile.c",
                     "App/detect/gate_package.c", "App/detect/gate_profile_default.c",
                     "App/detect/calibration_record.c", "App/detect/highpass_cal.c",
                     "tools/tests/gate_store_test.c", "-lm", "-o", gate_store])
        run([gate_store])
        shot_timing = str(Path(temporary) / ("shot_timing" + suffix))
        run(flags + ["Common/shot_timing.c", "tools/tests/shot_timing_test.c", "-lm", "-o", shot_timing])
        run([shot_timing])
        shot_output = str(Path(temporary) / ("shot_output" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h", "App/comm/shot_report.c",
                     "Common/shot_timing.c", "tools/tests/gate_shot_output_test.c",
                     "-o", shot_output])
        run([shot_output])
        clock_pulse = str(Path(temporary) / ("clock_pulse" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h", "App/bsp/driver_logic.c",
                     "App/bsp/sample_clock.c", "App/bsp/pulse_out.c",
                     "tools/tests/clock_pulse_test.c", "-o", clock_pulse])
        for scenario in ("probe", "base0", "base2000", "base4001", "base65536", "base100000",
                         "wrap", "queue_switch", "armed_switch", "arm_fail", "physical0",
                         "physical2000", "physical100000", "physical_wrap"):
            run([clock_pulse, scenario])
        for independent in (0, 1):
            power = str(Path(temporary) / (f"power_topology_{independent}" + suffix))
            run(flags + [f"-DBOARD_VDDA_INDEPENDENT={independent}", "-include", "tools/tests/mock_hal.h",
                         "App/bsp/power_monitor.c", "tools/tests/power_topology_test.c", "-o", power])
            run([power])
        hardware = str(Path(temporary) / ("hardware" + suffix))
        runtime = ["App/bsp/driver_logic.c", "App/bsp/sample_clock.c", "App/bsp/adc_stream.c",
                   "App/bsp/analog_out.c", "App/bsp/emitter_pwm.c", "App/bsp/power_monitor.c",
                   "App/comm/can_raw.c", "App/comm/shot_report.c", "Common/shot_timing.c",
                   "App/startup_config.c", "App/detect/startup_cal.c", "App/detect/highpass_cal.c",
                   "App/detect/calibration_record.c", "App/detect/gate_profile.c",
                   "App/detect/gate_package.c", "App/detect/gate_profile_store.c",
                   "App/detect/gate_profile_default.c", "App/detect/gate_detector.c",
                   "App/bsp/cal_store.c", "App/comm/cal_control.c",
                   "tools/tests/mock_flash.c",
                   "App/app/gate_app.c", "App/app/gate_marker.c", "App/app/main_app.c",
                   "tools/tests/mock_runtime.c"]
        sources = runtime + ["tools/tests/driver_hardware_test.c"]
        run(flags + ["-DDRIVER_TEST_CLOCK_READ_HOOK", "-include", "tools/tests/mock_hal.h"] + sources + ["-o", hardware])
        run([hardware])
        store = str(Path(temporary) / ("cal_store" + suffix))
        run(flags + ["App/bsp/cal_store.c", "tools/tests/cal_store_test.c", "-o", store])
        run([store])
        for scenario in ("cal_timeout", "diff_cal_timeout", "ready_timeout", "stop_timeout", "disable_timeout", "bad_clock", "diag_gap", "dma_arm_failure"):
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
        static = str(Path(temporary) / ("startup_static" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h"] + runtime +
            ["tools/tests/startup_static_test.c", "-o", static])
        for scenario in ("normal", "dac_delay", "dac_failure", "opamp_failure", "boot_recover",
                         "cancel_transition", "light_common", "light_saturation", "cancel_light_check",
                         "light_clock_late", "light_step", "light_power_loss", "light_output_loss",
                         "light_adc_error", "cancel_light_cal", "pwm_change", "manual_diagnostic",
                         "light_diagnostic_failure", "light_stats_clipping", "ready_output_loss"):
            run([static, scenario])
        hp_startup = str(Path(temporary) / ("highpass_startup" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h"] + runtime +
            ["tools/tests/highpass_startup_test.c", "-lm", "-o", hp_startup])
        for scenario in ("normal", "no_response", "clipping", "cancel_off", "cancel_fit", "cancel_dark",
                         "cancel_on", "cancel_light", "manual_enable", "manual_config", "drop", "power",
                         "output_loss", "clock_loss", "final_baseline", "raw", "save", "save_failure", "cancel_save", "boot_load", "boot_load_legacy"):
            run([hp_startup, scenario])
        gate_app = str(Path(temporary) / ("gate_app" + suffix))
        run(flags + ["-include", "tools/tests/mock_hal.h"] + runtime +
            ["tools/tests/gate_app_test.c", "-lm", "-o", gate_app])
        run([gate_app])
        for scenario in ("epoch_boundary", "mode_boundary", "epoch_backlog", "mode_backlog", "epoch_busy", "gap", "read_drop", "task_overflow",
                         "peak_overflow", "busy_retry", "busy_limit", "busy_expired", "partial", "cancel_pending"):
            run([gate_app, scenario])
        # 真实PulseOut路径：仅模拟DMA/外设，验证跨段时间原点、布防、实际比较与停流恢复新段。
        gate_app_real = str(Path(temporary) / ("gate_app_real" + suffix))
        run(flags + ["-DMOCK_REAL_PULSE_OUT", "-include", "tools/tests/mock_hal.h",
                     "App/bsp/pulse_out.c"] + runtime +
            ["tools/tests/gate_app_test.c", "-lm", "-o", gate_app_real])
        run([gate_app_real])
        for scenario in ("epoch_boundary", "mode_boundary", "epoch_backlog", "mode_backlog", "epoch_busy",
                         "task_overflow", "peak_overflow"):
            run([gate_app_real, scenario])
        gate_comm = str(Path(temporary) / ("gate_comm" + suffix))
        run(flags + ["-DMOCK_REAL_PULSE_OUT", "-include", "tools/tests/mock_hal.h",
                     "App/bsp/pulse_out.c"] + runtime +
            ["tools/tests/gate_comm_test.c", "-lm", "-o", gate_comm])
        run([gate_comm])



if __name__ == "__main__":
    main()
