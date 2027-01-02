"""Build the actual shared timestamp codec/recorder with a host compiler.

Covers the detector codec/reporter and the gimbal (ODW_Gimbal) shot-host
service. The gimbal tree is located with ODW_GIMBAL_DIR, then <root>/ODW_Gimbal,
then <root>/../Shoot_Detect_CMZY26/ODW_Gimbal. The shared Common/shot_timing.*
must match the detector copy (v2 wire, 0x528 speed frame, H2 recorder session
API); the old recording-branch copy is refused explicitly.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
REQUIRED = ("SHOT_SPEED_FRAME_ID 0x528U", "SHOT_WIRE_VERSION 2U", "ShotRecorder_SetEpoch")


def locate_gimbal():
    override = os.environ.get("ODW_GIMBAL_DIR")
    if override:
        candidate = Path(override).resolve()
        if (candidate / "Application" / "shot_host.c").exists():
            return candidate
        raise SystemExit(f"ODW_GIMBAL_DIR={override} has no Application/shot_host.c")
    for candidate in (ROOT / "ODW_Gimbal", ROOT.parent / "Shoot_Detect_CMZY26" / "ODW_Gimbal"):
        if (candidate / "Application" / "shot_host.c").exists():
            return candidate
    raise SystemExit("Cannot locate ODW_Gimbal (Application/shot_host.c); set ODW_GIMBAL_DIR")


def check_contract(directory, label):
    if not (directory / "shot_timing.c").exists() or not (directory / "shot_timing.h").exists():
        raise SystemExit(f"Missing {label} Common/shot_timing.* at {directory}")
    text = (directory / "shot_timing.h").read_text(encoding="utf-8", errors="replace")
    for token in REQUIRED:
        if token not in text:
            raise SystemExit(
                f"{label} Common at {directory} lacks '{token}' "
                "(old recording-branch copy or unsynchronized library)")


def main():
    compiler = shutil.which("gcc")
    if not compiler:
        raise SystemExit("Host gcc is required")
    gimbal = locate_gimbal()
    detector_common = ROOT / "Common"
    check_contract(detector_common, "detector")
    gimbal_common = Path(os.environ.get("ODW_SHOT_COMMON_DIR", gimbal / "Common")).resolve()
    check_contract(gimbal_common, "gimbal")
    for name in ("shot_timing.c", "shot_timing.h"):
        if (detector_common / name).read_bytes() != (gimbal_common / name).read_bytes():
            raise SystemExit(
                f"Shared library mismatch: {detector_common / name} != {gimbal_common / name}; "
                "both boards must compile the same aligned Common/shot_timing.*")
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
                        f"-I{gimbal / 'tests' / 'shot_host_shim'}",
                        f"-I{gimbal_common}", f"-I{gimbal / 'Application'}",
                        str(gimbal_common / "shot_timing.c"),
                        str(gimbal / "Application" / "shot_host.c"),
                        str(gimbal / "tests" / "shot_host_test.c"), "-o", host],
                       cwd=ROOT, check=True)
        subprocess.run([host], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
