"""Read-only checks before/after the user's manual CubeMX regeneration.

--ioc-only checks the planned configuration without requiring generated changes.
--compare-baseline also lists changes against the saved pre-regeneration snapshot.
No CubeMX invocation, source edits, builds, or runtime register overrides.

The gimbal tree is located with ODW_GIMBAL_DIR, then <root>/ODW_Gimbal, then
<root>/../Shoot_Detect_CMZY26/ODW_Gimbal. The gimbal project uses CMake; the
shot-host integration is checked at its CMake sources/includes and call sites.
"""
from pathlib import Path
import argparse
import ast
import hashlib
import json
import os
import re

ROOT = Path(__file__).resolve().parents[1]


def locate_gimbal():
    override = os.environ.get("ODW_GIMBAL_DIR")
    if override:
        path = Path(override).resolve()
        if not (path / "C_Board_Standard_Robot.ioc").exists():
            raise SystemExit(f"ODW_GIMBAL_DIR={override} has no C_Board_Standard_Robot.ioc")
        return path
    for candidate in (ROOT / "ODW_Gimbal", ROOT.parent / "Shoot_Detect_CMZY26" / "ODW_Gimbal"):
        if (candidate / "C_Board_Standard_Robot.ioc").exists():
            return candidate
    raise SystemExit("Cannot locate ODW_Gimbal (C_Board_Standard_Robot.ioc); set ODW_GIMBAL_DIR")


def read(path):
    return Path(path if Path(path).is_absolute() else ROOT / path).read_text(
        encoding="utf-8-sig", errors="replace")


def ioc(path):
    result = {}
    for line in read(path).splitlines():
        if "=" not in line or line.startswith("#"):
            continue
        key, value = line.split("=", 1)
        key = key.replace(r"\ ", " ").replace(r"\#", "#")
        if key in result:
            raise ValueError(f"{path}: duplicate key {key}")
        result[key] = value
    return result


def generated(path):
    return re.sub(r"/\* USER CODE BEGIN.*?/\* USER CODE END.*?\*/", "", read(path), flags=re.S)


def normalized(value):
    value = re.sub(r"\s+", "", value)
    if not re.fullmatch(r"[0-9xXa-fA-F()+*\-/]+", value):
        return value
    def number(node):
        if isinstance(node, ast.Constant) and isinstance(node.value, int):
            return node.value
        if isinstance(node, ast.BinOp):
            left, right = number(node.left), number(node.right)
            if isinstance(node.op, ast.Add): return left + right
            if isinstance(node.op, ast.Sub): return left - right
            if isinstance(node.op, ast.Mult): return left * right
        raise ValueError(value)
    try:
        return number(ast.parse(value, mode="eval").body)
    except (ValueError, SyntaxError):
        return value


def body(source, function):
    match = re.search(r"\bvoid\s+" + re.escape(function) + r"\(void\)\s*\{(.*?)\n\}", source, re.S)
    return match.group(1) if match else ""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ioc-only", action="store_true")
    parser.add_argument("--compare-baseline", action="store_true")
    options = parser.parse_args()
    errors = []
    checked = 0
    gimbal_root = locate_gimbal()

    def expect(label, actual, wanted):
        nonlocal checked
        checked += 1
        if actual != wanted:
            errors.append(f"{label}: got {actual!r}; expected {wanted!r}")

    def assignment(label, source, field, wanted):
        values = re.findall(re.escape(field) + r"\s*=\s*([^;]+);", source)
        expect(f"{label}: {field}", [normalized(v) for v in values], [normalized(wanted)])

    detector = ioc("Shoot_Detect_CMZY26.ioc")
    gimbal = ioc(gimbal_root / "C_Board_Standard_Robot.ioc")
    can_fields = {
        "Mode": ("Mode", "CAN_MODE_NORMAL"),
        "SJW": ("SyncJumpWidth", "CAN_SJW_1TQ"),
        "TTCM": ("TimeTriggeredMode", "DISABLE"),
        "AWUM": ("AutoWakeUp", "DISABLE"),
        "RFLM": ("ReceiveFifoLocked", "DISABLE"),
        "TXFP": ("TransmitFifoPriority", "DISABLE"),
    }
    for label, config, name, prescaler, bs1, recovery, source_file in [
        ("detector", detector, "CAN1", "5", "CAN_BS1_12TQ", "ENABLE", "Core/Src/main.c"),
        ("gimbal", gimbal, "CAN1", "3", "CAN_BS1_10TQ", "DISABLE", gimbal_root / "Src" / "can.c"),
        ("gimbal", gimbal, "CAN2", "3", "CAN_BS1_10TQ", "DISABLE", gimbal_root / "Src" / "can.c"),
    ]:
        fields = dict(can_fields)
        fields.update({"Prescaler": ("Prescaler", prescaler), "BS1": ("TimeSeg1", bs1),
                       "BS2": ("TimeSeg2", "CAN_BS2_3TQ"),
                       "ABOM": ("AutoBusOff", recovery), "NART": ("AutoRetransmission", recovery)})
        registered = config.get(name + ".IPParameters", "").split(",")
        function = body(generated(source_file), "MX_" + name + "_Init") if not options.ioc_only else ""
        # CubeMX may omit default-valued keys when it saves the IOC again.
        # Full post-generation checks still verify the actual generated values.
        defaults = {key: value for key, (_, value) in can_fields.items()}
        defaults.update({"Prescaler": "16", "BS1": "CAN_BS1_1TQ", "BS2": "CAN_BS2_1TQ",
                         "ABOM": "DISABLE", "NART": "DISABLE"})
        for key, (field, value) in fields.items():
            fallback = defaults[key] if not options.ioc_only else None
            expect(f"{label} IOC {name}.{key}", config.get(name + "." + key, fallback), value)
            expect(f"{label} IOC {name}.IPParameters includes {key}",
                   key in registered or (not options.ioc_only and value == defaults[key]), True)
            if not options.ioc_only:
                assignment(source_file, function, "h" + name.lower() + ".Init." + field, value)
        expect(f"{label} IOC {name} bitrate", config.get(name + ".CalculateBaudRate"), "1000000")

    for timer, values in {"TIM1": ("0", "65535"), "TIM15": ("0", "65535"),
                          "TIM2": ("0", "100-1"), "TIM16": ("80-1", "65535")}.items():
        for key, value in zip(("Prescaler", "Period"), values):
            fallback = "missing" if options.ioc_only else ("0" if key == "Prescaler" else
                        ("4294967295" if timer == "TIM2" else "65535"))
            expect(f"detector IOC {timer}.{key}", normalized(detector.get(timer + "." + key, fallback)), normalized(value))
            if not options.ioc_only:
                assignment("Core/Src/main.c", body(generated("Core/Src/main.c"), "MX_" + timer + "_Init"),
                           "h" + timer.lower() + ".Init." + key, value)
    for key, value in {
        "ADC1.ClockPrescaler": "ADC_CLOCK_SYNC_PCLK_DIV2",
        "ADC1.ExternalTrigConv": "ADC_EXTERNALTRIG_T2_TRGO",
        "VP_TIM1_VS_ControllerModeClock.Mode": "Clock Mode",
        "VP_TIM1_VS_ClockSourceITR.Mode": "TriggerSource_ITR1",
        "VP_TIM15_VS_ControllerModeClock.Mode": "Clock Mode",
        "VP_TIM15_VS_ClockSourceITR.Mode": "TriggerSource_ITR0",
        "TIM2.ClockPrescaler": "TIM_CLOCKPRESCALER_DIV2",
        "TIM2.TIM_MasterOutputTrigger": "TIM_TRGO_UPDATE",
    }.items():
        expect("detector IOC " + key, detector.get(key), value)

    for label, config, timebase, tick_priority in [("detector", detector, "TIM7", "15"),
                                                  ("gimbal", gimbal, "TIM2", "0")]:
        expect(label + " IOC HAL timebase", config.get("NVIC.TimeBaseIP"), timebase)
        fields = config["NVIC." + timebase + "_IRQn"].replace(r"\:", ":").split(":")
        expect(label + " IOC HAL tick priority", fields[1], tick_priority)
        if not options.ioc_only:
            base = (ROOT / "Core") if label == "detector" else gimbal_root
            family = "l4" if label == "detector" else "f4"
            assignment(label + " generated HAL timebase",
                       generated(base / "Src" / f"stm32{family}xx_hal_timebase_tim.c"),
                       "h" + timebase.lower() + ".Instance", timebase)
            conf = read(base / "Inc" / f"stm32{family}xx_hal_conf.h")
            match = re.search(r"#define\s+TICK_INT_PRIORITY\s+(\d+)U?\b", conf)
            expect(label + " generated TICK_INT_PRIORITY", match.group(1) if match else None, tick_priority)

    for irq, enabled, priority in [("DMA2_Channel3_IRQn", True, "1"), ("TIM6_DAC_IRQn", False, "15")]:
        fallback = "false:" + priority + ":0" if not options.ioc_only and not enabled else "missing:missing:missing"
        fields = detector.get("NVIC." + irq, fallback).replace(r"\:", ":").split(":")
        expect("detector IOC " + irq + " enabled", fields[0], str(enabled).lower())
        expect("detector IOC " + irq + " priority", fields[1], priority)
        if not options.ioc_only:
            source = generated("Core/Src/main.c") + generated("Core/Src/stm32l4xx_hal_msp.c")
            expect("detector generated " + irq + " enabled", bool(re.search(r"HAL_NVIC_EnableIRQ\(" + irq + r"\)", source)), enabled)
            if enabled:
                match = re.search(r"HAL_NVIC_SetPriority\(" + irq + r",\s*(\d+),\s*0\)", source)
                expect("detector generated " + irq + " priority", match.group(1) if match else None, priority)

    if not options.ioc_only:
        task_source = generated(gimbal_root / "Src" / "freertos.c")
        priorities = {"2": "osPriorityHigh", "1": "osPriorityAboveNormal", "0": "osPriorityNormal", "-1": "osPriorityBelowNormal"}
        for item in gimbal["FREERTOS.Tasks01"].split(";"):
            name, priority, stack, entry, *_ = item.split(",")
            pattern = rf"osThreadDef\({name},\s*{entry},\s*{priorities[priority]},\s*0,\s*{stack}\)"
            expect("gimbal generated task " + name, bool(re.search(pattern, task_source)), True)
        for file, snippet in {
            "Core/Src/main.c": "App_Loop();",
            gimbal_root / "Src" / "main.c": "ShotHost_Init();",
            gimbal_root / "Src" / "freertos.c": "ShotHost_Service();",
            "Makefile": "-include app.mk",
        }.items():
            expect(f"{file} preserves {snippet}", snippet in read(file), True)
        # 云台已改为 CMake：检查显式共享库源/包含路径与主机服务文件。
        cmake = read(gimbal_root / "CMakeLists.txt")
        for snippet in ("ODW_SHOT_COMMON_DIR", "${ODW_SHOT_COMMON_DIR}/shot_timing.c",
                        "${_odw_shot_common_c}", "Application/*.c"):
            expect("gimbal CMakeLists references " + snippet, snippet in cmake, True)
        for relative in ("Application/shot_host.c", "Application/shot_host.h",
                         "Common/shot_timing.c", "Common/shot_timing.h", "Common/shot_control.h",
                         "tests/shot_host_test.c", "tests/shot_host_shim/includes.h",
                         "tools/test_shot_host.py"):
            expect("gimbal has " + relative, (gimbal_root / relative).exists(), True)
        header = read(gimbal_root / "Common" / "shot_timing.h")
        for token in ("SHOT_SPEED_FRAME_ID 0x528U", "SHOT_WIRE_VERSION 2U", "ShotRecorder_SetEpoch"):
            expect("gimbal shared library has " + token, token in header, True)
        if (ROOT / "Common" / "shot_timing.h").exists():
            for name in ("shot_timing.c", "shot_timing.h"):
                expect("detector/gimbal Common/" + name + " identical",
                       (ROOT / "Common" / name).read_bytes() ==
                       (gimbal_root / "Common" / name).read_bytes(), True)

    if options.compare_baseline:
        pointer = ROOT / "build/ioc-alignment-baseline.txt"
        if not pointer.exists():
            errors.append("No saved regeneration baseline: build/ioc-alignment-baseline.txt")
        else:
            baseline = Path(pointer.read_text(encoding="utf-8").strip())
            manifest = json.loads((baseline / "manifest.json").read_text(encoding="utf-8"))
            changed = []
            for relative, expected_hash in manifest.items():
                path = ROOT / relative
                if not path.exists(): changed.append("MISSING " + relative)
                elif hashlib.sha256(path.read_bytes()).hexdigest() != expected_hash: changed.append("CHANGED " + relative)
            print("Baseline:", baseline)
            print("\n".join(changed) if changed else "No differences from baseline.")
    if errors:
        print(f"FAIL: {len(errors)} mismatch(es) in {checked} checks")
        print("\n".join("  " + error for error in errors))
        raise SystemExit(1)
    print(f"PASS: {checked} {'IOC-only' if options.ioc_only else 'IOC/generated/integration'} checks")


if __name__ == "__main__":
    main()
