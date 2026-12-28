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
                 "-IApp", "-IApp/bsp", "-IApp/comm", "-ICore/Inc"]
        logic = str(Path(temporary) / ("logic" + suffix))
        run(flags + ["App/bsp/driver_logic.c", "tools/tests/driver_logic_test.c", "-o", logic])
        run([logic])
        hardware = str(Path(temporary) / ("hardware" + suffix))
        sources = ["App/bsp/driver_logic.c", "App/bsp/sample_clock.c", "App/bsp/adc_stream.c",
                   "App/bsp/analog_out.c", "App/bsp/emitter_pwm.c", "tools/tests/driver_hardware_test.c"]
        run(flags + ["-DDRIVER_TEST_CLOCK_READ_HOOK", "-include", "tools/tests/mock_hal.h"] + sources + ["-o", hardware])
        run([hardware])
        for name, sources in [
            ("pulse", ["App/bsp/driver_logic.c", "App/bsp/pulse_out.c", "tools/tests/pulse_hardware_test.c"]),
            ("can", ["App/comm/can_raw.c", "tools/tests/can_hardware_test.c"]),
        ]:
            executable = str(Path(temporary) / (name + suffix))
            run(flags + ["-include", "tools/tests/mock_hal.h"] + sources + ["-o", executable])
            run([executable])


if __name__ == "__main__":
    main()
