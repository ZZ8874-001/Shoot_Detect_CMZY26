"""Build the frozen GateProfile (JSON + 256-byte binary ABI) from the 2027-01-01 captures.

Research-side tool (develop_recording-1). Uses the same FIF5 replay algorithm as
tools/replay_gate_dsp.py. Outputs:
  Docs/Analysis/GateDSP_40/GateProfile.json
  Docs/Analysis/GateDSP_40/gate_profile.bin
  Docs/Analysis/GateDSP_40/frozen_spec.json

The provisional profile carries exploratory L/delta fitted on the 7cad sweep
>= 12 m/s. It is NOT authorised for formal speed output (flags: provisional,
speed_authorized=0); speed still requires a new independent acceptance dataset.
"""
from __future__ import annotations

import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import analyze_recorded_waveforms as prior  # noqa: E402
import replay_gate_dsp as replay  # noqa: E402

OUTPUT = ROOT / "Docs" / "Analysis" / "GateDSP_40"

PROFILE_MAGIC = 0x31525047      # "GPR1" little-endian bytes
PROFILE_SCHEMA = 1
PROFILE_SIZE = 256
ALGORITHM_ID = 0x00010001       # gate streaming FIR5/double-window v1
FIR_ID = 1                      # FIR5 [13,30,42,30,13]/128
TEMPLATE_ID = 1                 # median of 40 valid 7cad captures
OPTICAL_ASSEMBLY_ID = 1

FLAG_PROVISIONAL = 1 << 0
FLAG_SPEED_AUTHORIZED = 1 << 1
FLAG_SENSITIVE = 1 << 2
FLAG_GUARD = 1 << 3


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def q16(x: float) -> int:
    return int(round(x * 65536.0))


def build() -> dict:
    caps, manifest = replay.inputs()
    shapes, template = replay.get_template(caps)
    rows = replay.real_events(caps, shapes, template)
    valid = [r for r in rows if r["status"] == "valid" and r["passed"] == 1]
    train = [r for r in valid if not r["session"].startswith("6936") and r["v_ref_mps"] >= 12]
    if len(train) != 24 or len(shapes) != 40:
        raise RuntimeError(f"unexpected training set: train={len(train)} template={len(shapes)}")
    v = np.array([r["v_ref_mps"] for r in train], float)
    w_ms = np.array([r["w50"] * 0.01 for r in train], float)
    length_mm, delta_ms = prior.fit(v, w_ms, True)
    repeat = [r for r in valid if r["session"].startswith("6936")]
    pred = length_mm / (np.array([r["w50"] * 0.01 for r in repeat]) - delta_ms)
    err_pct = 100.0 * (pred / np.array([r["v_ref_mps"] for r in repeat]) - 1.0)
    template_q14 = np.rint(np.asarray(template, float) * 16384.0).astype(np.int16)
    # Provisional speed domain: training >=12 m/s widths 61.24..128.32 samples,
    # widened to 50..160 samples (0.5..1.6 ms); outside domain speed is invalid.
    width_min_samples, width_max_samples = 50.0, 160.0
    flags = FLAG_PROVISIONAL | FLAG_SENSITIVE | FLAG_GUARD
    note = (b"prov L/delta 7cad >=12m/s n=24; ~50mm downstream; unaccepted")
    assert len(note) <= 64
    fields = {
        "magic": PROFILE_MAGIC,
        "schema": PROFILE_SCHEMA,
        "size_bytes": PROFILE_SIZE,
        "algorithm_id": ALGORITHM_ID,
        "profile_id": 1,
        "sample_hz": replay.FS,
        "fir_id": FIR_ID,
        "template_id": TEMPLATE_ID,
        "optical_assembly_id": OPTICAL_ASSEMBLY_ID,
        "flags": flags,
        "length_um_q16": q16(length_mm * 1000.0),
        "delta_q16_samples": q16(delta_ms * 100.0),  # ms -> samples (10 us tick = 0.01 ms)
        "width_min_q16": q16(width_min_samples),
        "width_max_q16": q16(width_max_samples),
        "speed_min_mm_s": 1000,
        "speed_max_mm_s": 40000,
        "thr_w4_codes": 24,
        "thr_w16_codes": 16,
        "thr_w4_nominal": 24,
        "thr_w16_nominal": 36,
        "min_jump_codes": 80,
        "rescue_min_jump_codes": 50,
        "min_width_points": 30,
        "max_width_points": 1800,
        "min_pair_gap": 30,
        "max_pair_gap": 1800,
        "guard_ratio_q8": 64,
        "jump_ratio_min_q8": 141,
        "jump_ratio_max_q8": 410,
        "asymmetry_min_q8": 115,
        "asymmetry_max_q8": 563,
        "edge_ratio_min_q12": 143,
        "edge_ratio_max_q12": 696,
        "fill_min_q8": 205,
        "fill_relaxed_q8": 128,
        "fill_ratio_q8": 77,
        "drop_relax_q8": 38,
        "width_relax_points": 200,
        "shape_max_rms_q8": 26,
        "shape_rescue_rms_q8": 13,
        "tail_min_codes": 8,
        "tail_min_ratio_q16": 1638,
        "max_exceed_points": 256,
    }
    head_fmt = "<IHHIIIIIIIIIII I I I I"  # magic..speed_max (placed below explicitly)
    # Pack explicitly to keep the C struct layout obvious.
    buf = bytearray(256)
    off = 0

    def put(fmt: str, *values):
        nonlocal off
        data = struct.pack(fmt, *values)
        buf[off:off + len(data)] = data
        off += len(data)

    put("<I", fields["magic"])
    put("<HH", fields["schema"], fields["size_bytes"])
    for key in ("algorithm_id", "profile_id", "sample_hz", "fir_id", "template_id",
                "optical_assembly_id", "flags", "length_um_q16", "delta_q16_samples",
                "width_min_q16", "width_max_q16", "speed_min_mm_s", "speed_max_mm_s"):
        put("<I", fields[key] & 0xFFFFFFFF)
    for key in ("thr_w4_codes", "thr_w16_codes", "thr_w4_nominal", "thr_w16_nominal",
                "min_jump_codes", "rescue_min_jump_codes", "min_width_points",
                "max_width_points", "min_pair_gap", "max_pair_gap", "guard_ratio_q8",
                "jump_ratio_min_q8", "jump_ratio_max_q8", "asymmetry_min_q8",
                "asymmetry_max_q8", "edge_ratio_min_q12", "edge_ratio_max_q12",
                "fill_min_q8", "fill_relaxed_q8", "fill_ratio_q8", "drop_relax_q8",
                "width_relax_points", "shape_max_rms_q8", "shape_rescue_rms_q8",
                "tail_min_codes", "tail_min_ratio_q16", "max_exceed_points", "reserved16"):
        put("<H", fields.get(key, 0))
    assert off == 116, off
    for edge in range(2):
        for i in range(17):
            put("<h", int(template_q14[edge, i]))
    assert off == 184, off
    put("<64s", note.ljust(64, b"\x00"))
    assert off == 248, off
    crc = zlib.crc32(bytes(buf[:248])) & 0xFFFFFFFF
    put("<I", crc)
    put("<I", 0)
    assert off == 256, off
    fields["crc32"] = crc
    fields["template_q14"] = template_q14.tolist()
    fields["reference_note"] = note.decode("ascii")
    json_doc = {
        "schema": PROFILE_SCHEMA,
        "profile_id": fields["profile_id"],
        "algorithm_id": ALGORITHM_ID,
        "fir_id": FIR_ID,
        "template_id": TEMPLATE_ID,
        "optical_assembly_id": OPTICAL_ASSEMBLY_ID,
        "flags": flags,
        "flag_bits": {"provisional": FLAG_PROVISIONAL, "speed_authorized": FLAG_SPEED_AUTHORIZED,
                      "sensitive": FLAG_SENSITIVE, "guard": FLAG_GUARD},
        "sample_hz": replay.FS,
        "template_phase": [float(x) for x in replay.GRID],
        "template_q14": template_q14.tolist(),
        "template_float": np.asarray(template, float).tolist(),
        "calibration": {
            "length_mm": length_mm,
            "length_um_q16": fields["length_um_q16"],
            "delta_us": delta_ms * 1000.0,
            "delta_q16_samples": fields["delta_q16_samples"],
            "fit_n": len(train),
            "fit_criteria": "7cad sweep >=12 m/s, relative width residual least squares",
            "repeat_session_err_pct": {
                "n": len(repeat),
                "bias_pct": float(err_pct.mean()),
                "median_abs_pct": float(np.median(np.abs(err_pct))),
                "p95_abs_pct": float(np.percentile(np.abs(err_pct), 95)),
                "max_abs_pct": float(np.max(np.abs(err_pct))),
            },
            "provisional": True,
            "reference_note": fields["reference_note"],
        },
        "speed_domain": {
            "width_samples_min": width_min_samples,
            "width_samples_max": width_max_samples,
            "width_min_q16": fields["width_min_q16"],
            "width_max_q16": fields["width_max_q16"],
            "speed_min_mm_s": fields["speed_min_mm_s"],
            "speed_max_mm_s": fields["speed_max_mm_s"],
            "training_width_samples": [float((w_ms * 100.0).min()), float((w_ms * 100.0).max())],
        },
        "thresholds": {k: fields[k] for k in fields if k.startswith(("thr_", "min_", "max_",
                                                                     "guard_", "jump_", "asymmetry_",
                                                                     "edge_ratio_", "fill_", "drop_",
                                                                     "width_relax_", "shape_", "tail_")) and k != "max_exceed_points"},
        "binary": {"size_bytes": PROFILE_SIZE, "crc32": crc, "sha256": hashlib.sha256(bytes(buf)).hexdigest()},
        "frozen": {
            "replay_script_sha256": sha256_file(TOOLS / "replay_gate_dsp.py"),
            "analysis_script_sha256": sha256_file(TOOLS / "analyze_recorded_waveforms.py"),
            "builder_script_sha256": sha256_file(Path(__file__).resolve()),
            "input_manifest_sha256": sha256_file(ROOT / "Docs/Analysis/Waveform_20270101/INPUT_SHA256SUMS"),
            "input_files": len(manifest),
            "template_sources": len(shapes),
        },
    }
    return {"binary": bytes(buf), "json": json_doc, "fields": fields}


def main() -> None:
    result = build()
    OUTPUT.mkdir(parents=True, exist_ok=True)
    (OUTPUT / "gate_profile.bin").write_bytes(result["binary"])
    (OUTPUT / "GateProfile.json").write_text(
        json.dumps(result["json"], ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    spec = {
        "algorithm_id": result["json"]["algorithm_id"],
        "fir": [13, 30, 42, 30, 13],
        "fir_divisor": 128,
        "fir_round": "floor((s+64)/128)",
        "polarity": "x=2048-adc_raw; occlusion positive",
        "window_difference": "D_W[k]=mean(y[k:k+W])-mean(y[k-W:k]); split at k-0.5",
        "scales": [4, 16],
        "primary_thresholds_codes": [24, 16],
        "nominal_thresholds_codes": [24, 36],
        "guard_rule": "negative peak < 25% of current entry peak and <=1800 pts skipped",
        "long_exceed_points": 256,
        "pair_gap_points": [30, 1800],
        "levels": [0.10, 0.30, 0.50, 0.70, 0.90],
        "median_window": 5,
        "offset_rule": "max(6,round(0.12*w0))",
        "template_grid": [-0.12, 0.12, 17],
        "template_q14": result["json"]["template_q14"],
        "shape_checks": {
            "regular_min_jump_codes": 80, "rescue_min_jump_codes": 50,
            "jump_ratio": [0.55, 1.60], "asymmetry": [0.45, 2.20],
            "edge_ratio": [0.035, 0.17], "shape_rms_max": 0.10, "shape_rms_rescue": 0.05,
            "fill_min": 0.80, "fill_relaxed": 0.50, "fill_threshold_ratio": 0.30,
            "fill_relax_condition": "w50>200 and drop>0.15",
            "tail_rule": "pre-post>8 codes and >2.5% amp_in",
        },
        "speed_frame": "0x528 DLC8 big-endian: seq u16, epoch u32, speed mm/s u16; 0xFFFF invalid; 1000..40000 valid",
        "output_delay_ticks": 3000,
        "profile": result["json"]["frozen"],
        "profile_bin_sha256": result["json"]["binary"]["sha256"],
    }
    (OUTPUT / "frozen_spec.json").write_text(
        json.dumps(spec, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print("GateProfile built: L=%.6fmm delta=%.6fus repeat_p95=%.4f%% template_n=%d crc=0x%08X sha=%s"
          % (result["json"]["calibration"]["length_mm"],
             result["json"]["calibration"]["delta_us"],
             result["json"]["calibration"]["repeat_session_err_pct"]["p95_abs_pct"],
             result["json"]["frozen"]["template_sources"],
             result["json"]["binary"]["crc32"],
             result["json"]["binary"]["sha256"][:16]))
    print("wrote", OUTPUT / "GateProfile.json", OUTPUT / "gate_profile.bin", OUTPUT / "frozen_spec.json")


if __name__ == "__main__":
    main()
