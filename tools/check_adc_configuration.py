"""Read-only gate for the user-managed CubeMX configuration and generated ADC rank."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def main():
    config = (ROOT / "Shoot_Detect_CMZY26.ioc").read_text(encoding="utf-8-sig")
    generated = (ROOT / "Core/Src/main.c").read_text(encoding="utf-8-sig")
    errors = []
    expected = {
        "Channel": "ADC_CHANNEL_5",
        "Rank": "1",
        "SingleDiff": "ADC_DIFFERENTIAL_ENDED",
        "SamplingTime": "ADC_SAMPLETIME_12CYCLES_5",
    }
    for field, value in expected.items():
        key = field + r"-0\#ChannelRegularConversion"
        match = re.search(r"^ADC1\." + re.escape(key) + r"=(.+)$", config, re.MULTILINE)
        actual = match.group(1).strip() if match else "missing"
        if actual != value:
            errors.append(f"Shoot_Detect_CMZY26.ioc: ADC1.{key}={actual}; expected {value}")
    match = re.search(r"static void MX_ADC1_Init\(void\)\s*\{(.*?)\n\}", generated, re.DOTALL)
    if not match:
        errors.append("Core/Src/main.c: MX_ADC1_Init body missing")
    else:
        body = match.group(1)
        # A second assignment in USER CODE must never make a stale generated rank pass.
        body = re.sub(r"/\* USER CODE BEGIN.*?/\* USER CODE END.*?\*/", "", body, flags=re.DOTALL)
        for field, value in expected.items():
            wanted = "ADC_REGULAR_RANK_1" if field == "Rank" else value
            values = re.findall(r"sConfig\." + field + r"\s*=\s*(\w+)\s*;", body)
            if values != [wanted]:
                errors.append(f"Core/Src/main.c: generated sConfig.{field}={values}; expected [{wanted}]")
    if "hopamp1.Init.Mode = OPAMP_FOLLOWER_MODE;" not in generated:
        errors.append("Core/Src/main.c: OPAMP1 must retain OPAMP_FOLLOWER_MODE")
    if errors:
        raise SystemExit("FAIL: configuration mismatch; correct CubeMX and regenerate, without runtime overrides:\n" +
                         "\n".join(errors))
    print("PASS: CubeMX and generated rank1 are CH5 differential / 12.5 cycles; OPAMP remains follower")


if __name__ == "__main__":
    main()
