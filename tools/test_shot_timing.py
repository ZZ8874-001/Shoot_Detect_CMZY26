"""Build the actual shared timestamp codec/recorder with a host compiler."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import os

ROOT = Path(__file__).resolve().parents[1]

def main():
    compiler = shutil.which("gcc")
    if not compiler:
        raise SystemExit("Host gcc is required")
    with tempfile.TemporaryDirectory(prefix="shot-timing-") as directory:
        executable = str(Path(directory) / ("shot_test.exe" if os.name == "nt" else "shot_test"))
        subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-ICommon", "Common/shot_timing.c", "tools/tests/shot_timing_test.c",
                        "-o", executable], cwd=ROOT, check=True)
        subprocess.run([executable], cwd=ROOT, check=True)
        reporter = str(Path(directory) / ("shot_report.exe" if os.name == "nt" else "shot_report"))
        subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-ICommon", "-IApp", "-IApp/bsp", "-IApp/comm", "-IApp/app", "-ICore/Inc",
                        "-include", "tools/tests/mock_hal.h", "Common/shot_timing.c",
                        "App/comm/shot_report.c", "tools/tests/shot_report_test.c", "-o", reporter],
                       cwd=ROOT, check=True)
        subprocess.run([reporter], cwd=ROOT, check=True)
        host = str(Path(directory) / ("shot_host.exe" if os.name == "nt" else "shot_host"))
        subprocess.run([compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Werror",
                        "-Itools/tests/shot_host_shim", "-ICommon", "-IODW_Gimbal/Application",
                        "Common/shot_timing.c", "ODW_Gimbal/Application/shot_host.c",
                        "tools/tests/shot_host_test.c", "-o", host], cwd=ROOT, check=True)
        subprocess.run([host], cwd=ROOT, check=True)

if __name__ == "__main__":
    main()
