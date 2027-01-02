"""Read-only shot-data analysis; writes derived tables/figures, never capture files.

Python dependencies: numpy, scipy, matplotlib. Labels are reference readings,
not a claim of true velocity at the photogate. Offline smoothing is noncausal.
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
from pathlib import Path
import zlib

import numpy as np
from scipy import signal, optimize

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = Path(__file__).resolve().parents[1]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def crossing(y, level, direction, lo, hi, near):
    ii = np.arange(max(0, lo), min(len(y) - 1, hi))
    jj = ii[(direction * (y[ii] - level) <= 0) &
            (direction * (y[ii + 1] - level) > 0)]
    if not len(jj):
        return np.nan
    j = int(jj[np.argmin(abs(jj - near))])
    return float(j + (level - y[j]) / (y[j + 1] - y[j]))


def pulse_width(y, baseline, fraction, seed=None):
    peak = int(np.argmax(y[350:])) + 350 if seed is None else seed
    level = baseline + fraction * (y[peak] - baseline)
    left = right = peak
    while left > 0 and y[left - 1] > level:
        left -= 1
    while right + 1 < len(y) and y[right + 1] > level:
        right += 1
    a = crossing(y, level, 1, left - 2, left + 2, left)
    b = crossing(y, level, -1, right - 1, right + 2, right)
    return a, b, peak


def edge_levels(y, edge, direction):
    dy = direction * np.diff(y)
    peak = dy[edge]
    a = b = edge
    while a > 1 and dy[a - 1] > peak * .15:
        a -= 1
    while b + 9 < len(dy) and dy[b + 1] > peak * .15:
        b += 1
    low = float(np.median(y[max(0, a - 6):max(1, a - 1)]))
    high = float(np.median(y[b + 3:b + 8]))
    return a, b, low, high


def local_edge(y, edge, direction, progress):
    a, b, before, after = edge_levels(y, edge, direction)
    level = before + progress * (after - before)
    return crossing(y, level, direction, a - 2, b + 3, edge)


def decay_fit(y, start, stop, fs):
    if not np.isfinite(start + stop):
        return np.nan, np.nan
    ii = np.arange(max(0, int(np.ceil(start))), min(len(y), int(np.floor(stop))))
    if len(ii) < 8 or np.any(y[ii] <= 2):
        return np.nan, np.nan
    t = (ii - ii[0]) / fs
    log = np.log(y[ii])
    slope, offset = np.polyfit(t, log, 1)
    residual = log - (slope * t + offset)
    total = np.sum((log - np.mean(log)) ** 2)
    r2 = 1 - np.sum(residual ** 2) / total if total > 0 else np.nan
    return (-1000 / slope if slope < 0 else np.nan), float(r2)


def features(x, doc):
    fs = float(doc["adc_power"]["sample_hz"])
    trigger = int(doc["waveform"]["trigger_index"])
    dt_ms = 1000 / fs
    baseline = float(np.median(x[:350]))
    noise = float(np.std(x[:350], ddof=1))
    smooth = signal.savgol_filter(x.astype(float), 7, 2)
    pos = np.max(smooth[350:] - baseline)
    neg = np.max(baseline - smooth[350:])
    polarity = -1 if neg >= pos else 1
    z = polarity * (smooth - baseline)
    a, b, peak = pulse_width(z, 0, .5)
    if not np.isfinite(a + b) or b <= a:
        raise ValueError("Cannot extract a bounded dominant pulse")
    dz = np.diff(z)
    lower = max(350, int(a) - 120)
    entry = lower + int(np.argmax(dz[lower:peak + 1]))
    upper = min(len(z) - 1, int(b) + 140)
    exit_ = peak + int(np.argmin(dz[peak:upper]))
    en = {p: local_edge(z, entry, 1, p) for p in (.1, .5, .9)}
    ex = {p: local_edge(z, exit_, -1, p) for p in (.1, .5, .9)}
    width = (ex[.5] - en[.5]) * dt_ms
    snr = float(z[peak] / noise)
    raw = polarity * (x.astype(float) - baseline)
    raw_a = local_edge(raw, entry, 1, .5)
    raw_b = local_edge(raw, exit_, -1, .5)
    # 三点均值只作对照，禁止修改或回写输入数组。
    mean3 = np.convolve(raw, np.ones(3) / 3, mode="same")
    mean_a = local_edge(mean3, entry, 1, .5)
    mean_b = local_edge(mean3, exit_, -1, .5)
    w4 = np.convolve(raw, np.r_[np.ones(4), -np.ones(4)] / 4, mode="valid")
    pre_d4 = w4[:342]
    left_peak = np.max(w4[340:entry + 15])
    right_peak = -np.min(w4[max(350, exit_ - 15):exit_ + 15])
    output = {
        "polarity": polarity, "baseline_code": baseline, "pre_noise_rms_code": noise,
        "pre_mean3_rms_code": float(np.std(mean3[2:348], ddof=1)),
        "amplitude_code": float(z[peak]), "snr": snr,
        "min_code": int(x.min()), "max_code": int(x.max()),
        "entry_ms": (en[.5] - trigger) * dt_ms,
        "exit_ms": (ex[.5] - trigger) * dt_ms,
        "width_local50_ms": width, "width_global50_ms": (b - a) * dt_ms,
        "width_derivative_ms": (exit_ - entry) * dt_ms,
        "width_raw_local50_ms": (raw_b - raw_a) * dt_ms,
        "width_mean3_local50_ms": (mean_b - mean_a) * dt_ms,
        "width_local10_ms": (ex[.9] - en[.1]) * dt_ms,
        "width_local90_ms": (ex[.1] - en[.9]) * dt_ms,
        "entry_10_90_us": (en[.9] - en[.1]) * 1e6 / fs,
        "exit_10_90_us": (ex[.9] - ex[.1]) * 1e6 / fs,
        "entry_raw_10_90_us": (local_edge(raw, entry, 1, .9) - local_edge(raw, entry, 1, .1)) * 1e6 / fs,
        "exit_raw_10_90_us": (local_edge(raw, exit_, -1, .9) - local_edge(raw, exit_, -1, .1)) * 1e6 / fs,
        "area_eq_ms": float(np.sum(np.maximum(z[350:], 0)) / z[peak] * dt_ms),
        "d4_pre_rms": float(np.std(pre_d4, ddof=1)),
        "d4_entry_snr": float(left_peak / np.std(pre_d4, ddof=1)),
        "d4_exit_snr": float(right_peak / np.std(pre_d4, ddof=1)),
        "single_tick_width_percent": 100 * dt_ms / width,
        "end_offset_code": float(np.mean(z[-100:])),
    }
    for frac in (.1, .2, .3, .8):
        c, e, _ = pulse_width(z, 0, frac, peak)
        output[f"width_global{int(frac * 100)}_ms"] = (e - c) * dt_ms
    tau, r2 = decay_fit(z, en[.9] + 3, ex[.1] - 3, fs)
    output["block_decay_tau_ms"] = tau
    output["block_decay_log_r2"] = r2
    # 这是窗口内指数衰减描述，绝非完成单极点系统辨识。
    tail_start = exit_ + 10
    tail_stop = min(len(z) - 30, exit_ + 160)
    tau, r2 = decay_fit(-z, tail_start, tail_stop, fs)
    output["tail_decay_tau_ms"] = tau
    output["tail_decay_log_r2"] = r2
    frequency, psd = signal.periodogram(x[:350] - np.mean(x[:350]), fs)
    keep = frequency > 1000
    output["pre_dominant_hz"] = float(frequency[keep][np.argmax(psd[keep])])
    for tau_ms in (5, 10, 20, 55):
        # 理想单极点逆高通，仅离线敏感度试验；起点基线为零，不使用速度标签。
        integral = np.r_[0, np.cumsum((z[1:] + z[:-1]) * .5)] / (fs * tau_ms / 1000)
        corrected = z + integral
        aa, bb, _ = pulse_width(corrected, 0, .5, peak)
        output[f"width_inversehp{tau_ms}_ms"] = (bb - aa) * dt_ms
    return output, z


def read_captures(root):
    captures = []
    manifest = []
    errors = []
    for path in sorted(root.rglob("*.npz")):
        meta_path = path.with_suffix(".json")
        doc = json.loads(meta_path.read_text(encoding="utf-8"))
        with np.load(path, allow_pickle=False) as data:
            if data.files != ["adc_raw"]:
                raise ValueError(f"Unexpected NPZ members: {path}")
            x = data["adc_raw"].copy()
        w, integrity = doc["waveform"], doc["integrity"]
        crc = zlib.crc32(x.astype("<u2").tobytes())
        physical = np.roll(x, int(w["original_oldest_offset"]))
        checks = {
            "npz_sha256": digest(path) == w["sha256"],
            "logical_crc": crc == w["crc32"],
            "physical_crc": zlib.crc32(physical.astype("<u2").tobytes()) == integrity["mcu_crc32"],
            "shape_dtype": x.ndim == 1 and x.dtype == np.dtype("<u2") and len(x) == w["n_points"],
            "adc_range": bool(x.min() >= 0 and x.max() <= 4095),
            "source_indices": int(doc["source"]["trigger_abs"]) - int(doc["source"]["window_first"]) == w["trigger_index"],
            "sample_errors_zero": all(v == 0 for v in integrity["freeze_error_counts"].values()),
            "host_read_verified": integrity["host_read_verified"] is True,
        }
        if not all(checks.values()):
            errors.append({"path": path.as_posix(), "checks": checks})
        row = {
            "file": path.relative_to(root).as_posix(), "session": doc["identity"]["session_uuid"],
            "shot": doc["identity"]["capture_no"], "status": doc["annotation"]["status"],
            "v_ref_mps": doc["annotation"]["reference_speed_mps"], "n": len(x),
            "sample_hz": doc["adc_power"]["sample_hz"], "vdda_mv": doc["adc_power"]["vdda_mv"],
            "all_integrity_pass": all(checks.values()),
        }
        try:
            feat, z = features(x, doc)
        except ValueError as exc:
            if row["status"] == "valid":
                raise ValueError(f"Feature extraction failed for valid capture {path}: {exc}") from exc
            feat, z = {"feature_error": str(exc)}, x.astype(float) - np.median(x[:350])
        row.update(feat)
        if row["v_ref_mps"] is not None:
            for key, val in feat.items():
                if key.startswith("width_") and key.endswith("_ms"):
                    row["length_" + key[6:-3] + "_mm"] = row["v_ref_mps"] * val
        manifest.extend({"file": p.relative_to(root).as_posix(), "sha256": digest(p)} for p in (path, meta_path))
        captures.append({"row": row, "doc": doc, "x": x, "z": z})
    if errors:
        raise ValueError(f"Integrity failures: {errors}")
    return captures, manifest


def describe(values):
    x = np.asarray(values, dtype=float)
    x = x[np.isfinite(x)]
    return {"n": len(x), "min": float(np.min(x)), "median": float(np.median(x)),
            "max": float(np.max(x)), "mean": float(np.mean(x)), "sd": float(np.std(x, ddof=1)),
            "p05": float(np.percentile(x, 5)), "p95": float(np.percentile(x, 95))} if len(x) else {}


def error_stats(v, predicted):
    v, predicted = np.asarray(v), np.asarray(predicted)
    total = len(v)
    finite = np.isfinite(v) & np.isfinite(predicted) & (v > 0) & (predicted > 0)
    v, predicted = v[finite], predicted[finite]
    if not len(v):
        return {"n": 0, "n_total": total, "invalid_predictions": total}
    error = 100 * (predicted / v - 1)
    return {"n": len(error), "n_total": total, "invalid_predictions": total - len(error),
            "bias_pct": float(np.mean(error)),
            "median_abs_pct": float(np.median(abs(error))),
            "p95_abs_pct": float(np.percentile(abs(error), 95)),
            "max_abs_pct": float(np.max(abs(error)))}


def fit(v, w, affine, robust=False):
    lengths = v * w
    if not affine:
        return float(np.median(lengths)), 0.0
    initial = [np.median(lengths), 0.0]
    result = optimize.least_squares(lambda p: (p[0] + p[1] * v - lengths) / lengths,
                                    initial, loss="soft_l1" if robust else "linear",
                                    f_scale=.03, bounds=([1, -.3], [30, .3]))
    return tuple(float(t) for t in result.x)


def evaluate(captures):
    valid = [c for c in captures if c["row"]["status"] == "valid"]
    sweep = [c for c in valid if c["row"]["session"].startswith("7cad")]
    repeat = [c for c in valid if c["row"]["session"].startswith("6936")]
    summaries = {}
    for name, group in [("all_valid", valid), ("sweep", sweep), ("repeat14", repeat)]:
        summaries[name] = {key: describe([c["row"][key] for c in group]) for key in
                           ["v_ref_mps", "width_local50_ms", "length_local50_mm", "amplitude_code",
                            "pre_noise_rms_code", "pre_mean3_rms_code", "snr", "entry_10_90_us",
                            "exit_10_90_us", "entry_raw_10_90_us", "exit_raw_10_90_us",
                            "block_decay_tau_ms", "tail_decay_tau_ms", "pre_dominant_hz",
                            "d4_entry_snr", "d4_exit_snr"]}
    # 独立会话留出：不在repeat14上选阈值、比例或系数。
    train = [c for c in sweep if c["row"]["v_ref_mps"] >= 12]
    methods = ["global10", "global20", "global30", "global50", "global80", "local50", "derivative",
               "raw_local50", "mean3_local50", "inversehp5", "inversehp10", "inversehp20", "inversehp55"]
    models = []
    for method in methods:
        key = "width_" + method + "_ms"
        v = np.array([c["row"]["v_ref_mps"] for c in train])
        w = np.array([c["row"][key] for c in train])
        if not np.all(np.isfinite(w)):
            continue
        for affine in (False, True):
            length, delay = fit(v, w, affine)
            model = {"method": method, "type": "two_parameter" if affine else "one_parameter",
                     "L_mm": length, "delta_ms": delay, "train_n": len(train), "groups": {}}
            for name, group in [("train_sweep_ge12", train), ("repeat14_holdout", repeat),
                                ("all_valid", valid), ("sweep_ge4", [c for c in sweep if c["row"]["v_ref_mps"] >= 4])]:
                vg = np.array([c["row"]["v_ref_mps"] for c in group])
                wg = np.array([c["row"][key] for c in group])
                model["groups"][name] = error_stats(vg, length / (wg - delay))
            # 只在12m/s以上训练域内按参考速度2m/s分组；局部插值/边界外推均计入。
            fold_pred, fold_v = [], []
            groups = np.floor(v / 2).astype(int)
            for g in np.unique(groups):
                keep = groups != g
                l0, t0 = fit(v[keep], w[keep], affine)
                fold_pred.extend(l0 / (w[~keep] - t0)); fold_v.extend(v[~keep])
            model["groups"]["speed_group_holdout_ge12"] = error_stats(fold_v, fold_pred)
            models.append(model)
    # 诊断标注一致性用全扫速中位有效长度，不修改人工标注，不以此宣布异常记录错误。
    base_length = float(np.median([c["row"]["length_local50_mm"] for c in sweep]))
    suspects = []
    for c in valid:
        r = c["row"]
        r["diagnostic_v_mps"] = base_length / r["width_local50_ms"]
        r["label_disagreement_pct"] = 100 * (r["diagnostic_v_mps"] / r["v_ref_mps"] - 1)
        r["label_review_flag"] = abs(r["label_disagreement_pct"]) > 5
        if r["label_review_flag"]:
            suspects.append({k: r[k] for k in ("session", "shot", "v_ref_mps", "width_local50_ms",
                                               "length_local50_mm", "diagnostic_v_mps", "label_disagreement_pct")})
    return {"stats": summaries, "models": models, "diagnostic_length_mm": base_length,
            "review_not_exclusion": suspects,
            "training_domain": "sweep session, reference speed >=12m/s; independent repeat14 held out",
            "input_count": len(captures), "valid_count": len(valid), "invalid_count": len(captures) - len(valid)}


def plots(captures, summary, out):
    plt.rcParams.update({"font.size": 10, "axes.spines.top": False, "axes.spines.right": False})
    valid = sorted([c for c in captures if c["row"]["status"] == "valid"], key=lambda c: c["row"]["v_ref_mps"])
    selected = [valid[i] for i in (0, 3, 6, 12, 20, 30, 42, 55)]
    fig, axes = plt.subplots(4, 2, figsize=(13, 13), layout="constrained")
    for ax, c in zip(axes.flat, selected):
        r, x = c["row"], c["x"]
        t = (np.arange(len(x)) - 500) * .01
        ax.plot(t, x - r["baseline_code"], lw=.6, alpha=.6, label="raw")
        ax.plot(t, c["z"] * r["polarity"], lw=1, label="offline SG7")
        ax.axvline(r["entry_ms"], color="#c44", ls="--", lw=.8)
        ax.axvline(r["exit_ms"], color="#c44", ls="--", lw=.8)
        ax.set(title=f"{r['session'][:4]} #{r['shot']:02d}, reference {r['v_ref_mps']:.3f} m/s",
               xlabel="Time from RMS trigger (ms)", ylabel="ADC code minus local baseline")
        ax.grid(alpha=.2)
    fig.suptitle("Measured single-shot waveforms; dashed lines = independent local 50% crossings", fontsize=14)
    fig.savefig(out / "waveform_examples.png", dpi=150); plt.close(fig)

    fig, axes = plt.subplots(2, 2, figsize=(13, 9), layout="constrained")
    colors = {"7cad": "#007c91", "6936": "#c27320"}
    for prefix, color in colors.items():
        group = [c["row"] for c in valid if c["row"]["session"].startswith(prefix)]
        v = np.array([r["v_ref_mps"] for r in group])
        w = np.array([r["width_local50_ms"] for r in group])
        axes[0, 0].scatter(v, w, label=prefix, color=color, s=24)
        axes[0, 1].scatter(v, v * w, color=color, s=24)
        axes[1, 0].scatter(v, [r["entry_10_90_us"] for r in group], color=color, marker="v", s=20)
        axes[1, 0].scatter(v, [r["exit_10_90_us"] for r in group], color=color, marker="^", s=20)
        axes[1, 1].scatter(v, [r["block_decay_tau_ms"] for r in group], color=color, marker="s", s=20)
        axes[1, 1].scatter(v, [r["tail_decay_tau_ms"] for r in group], color=color, marker="x", s=25)
    vv = np.linspace(1.7, 28, 300)
    axes[0, 0].plot(vv, 17 / vv, "k--", label="17 mm / reference speed")
    axes[0, 0].legend(); axes[0, 0].set(xlabel="Reference speed (m/s)", ylabel="Local-50 width (ms)")
    axes[0, 1].axhline(17, color="k", ls="--")
    axes[0, 1].axhline(summary["diagnostic_length_mm"], color="grey", ls=":")
    for c in valid:
        r = c["row"]
        if r["label_review_flag"]:
            axes[0, 1].annotate(f"#{r['shot']}", (r["v_ref_mps"], r["length_local50_mm"]), fontsize=8)
    axes[0, 1].set(xlabel="Reference speed (m/s)", ylabel="Reference speed x width (mm)")
    axes[1, 0].set(xlabel="Reference speed (m/s)", ylabel="Edge 10-90% time (us), down=entry / up=exit")
    axes[1, 1].set(xlabel="Reference speed (m/s)", ylabel="Local decay time (ms), square=block / x=tail")
    for ax in axes.flat: ax.grid(alpha=.2)
    fig.suptitle("Raw-data features; reference disagreement is a review flag, not automatic relabeling")
    fig.savefig(out / "features.png", dpi=160); plt.close(fig)

    fig, axes = plt.subplots(2, 2, figsize=(13, 9), layout="constrained")
    repeat = sorted([c["row"] for c in valid if c["row"]["session"].startswith("6936")],
                    key=lambda r: r["shot"])
    idx = np.arange(1, len(repeat) + 1)
    axes[0, 0].plot(idx, [r["v_ref_mps"] for r in repeat], "o-", label="downstream reference")
    model = next(m for m in summary["models"] if m["method"] == "local50" and m["type"] == "one_parameter")
    axes[0, 0].plot(idx, [model["L_mm"] / r["width_local50_ms"] for r in repeat], "s-", label="sweep-trained, single length")
    axes[0, 0].legend(); axes[0, 0].set(xlabel="Independent repeat-session shot", ylabel="Speed (m/s)")
    names = ["global50", "local50", "raw_local50", "mean3_local50", "inversehp5", "inversehp10", "inversehp55"]
    show = [next(m for m in summary["models"] if m["method"] == n and m["type"] == "one_parameter") for n in names]
    for offset, group, label in [(-.18, "speed_group_holdout_ge12", "speed-group CV, >=12 m/s"),
                                  (.18, "repeat14_holdout", "independent repeat14 session")]:
        axes[0, 1].bar(np.arange(len(names)) + offset, [m["groups"][group]["p95_abs_pct"] for m in show],
                       width=.35, label=label)
    axes[0, 1].set_xticks(np.arange(len(names)), names, rotation=35, ha="right")
    axes[0, 1].set_ylabel("P95 absolute disagreement vs reference (%)"); axes[0, 1].legend(fontsize=8)
    frequencies, spectra = [], []
    for c in valid:
        f, p = signal.periodogram(c["x"][:350].astype(float), 100000)
        frequencies.append(f); spectra.append(p)
    axes[1, 0].semilogy(frequencies[0] / 1000, np.mean(spectra, axis=0))
    axes[1, 0].set(xlabel="Frequency (kHz)", ylabel="Pre-trigger mean PSD (code^2/Hz)")
    group = [c["row"] for c in valid]
    axes[1, 1].scatter([r["width_local50_ms"] * 1000 for r in group],
                        [(r["width_global50_ms"] - r["width_local50_ms"]) * 1000 for r in group], label="global50 - local50")
    axes[1, 1].scatter([r["width_local50_ms"] * 1000 for r in group],
                        [(r["width_raw_local50_ms"] - r["width_local50_ms"]) * 1000 for r in group], label="raw local50 - offline SG7")
    axes[1, 1].set(xlabel="Pulse width (us)", ylabel="Width-method difference (us)"); axes[1, 1].legend(fontsize=8)
    for ax in axes.flat: ax.grid(alpha=.2)
    fig.suptitle("Algorithm comparisons are exploratory; reference labels and 50 mm plane offset remain uncertain")
    fig.savefig(out / "method_comparison.png", dpi=160); plt.close(fig)

    for page in range((len(captures) + 15) // 16):
        fig, axes = plt.subplots(4, 4, figsize=(15, 12), layout="constrained")
        for ax, c in zip(axes.flat, captures[page * 16:(page + 1) * 16]):
            r = c["row"]
            t = (np.arange(len(c["x"])) - 500) * .01
            ax.plot(t, c["x"], lw=.7)
            ax.set_title(f"{r['session'][:4]} #{r['shot']:02d} {r['status']}\nv_ref={r['v_ref_mps']}", fontsize=9)
            ax.grid(alpha=.2); ax.set_xlabel("ms")
        fig.suptitle(f"All measured captures, page {page + 1}; invalid labels are preserved")
        fig.savefig(out / f"atlas_{page + 1}.png", dpi=130); plt.close(fig)


def json_clean(value):
    if isinstance(value, dict):
        return {k: json_clean(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [json_clean(v) for v in value]
    if isinstance(value, float) and not np.isfinite(value):
        return None
    return value


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=ROOT / "tools/waveform_recorder/captures")
    parser.add_argument("--output", type=Path, default=ROOT / "Docs/Analysis/Waveform_20270101")
    args = parser.parse_args()
    source, out = args.input.resolve(), args.output.resolve()
    if out == source or out.is_relative_to(source) or source.is_relative_to(out):
        raise SystemExit("Derived output and raw captures must be separate directories")
    captures, manifest = read_captures(source)
    if not captures:
        raise SystemExit("No captures")
    summary = evaluate(captures)
    out.mkdir(parents=True, exist_ok=True)
    rows = [c["row"] for c in captures]
    fields = list(dict.fromkeys(k for row in rows for k in row))
    with (out / "shot_features.csv").open("w", newline="", encoding="utf-8-sig") as f:
        writer = csv.DictWriter(f, fieldnames=fields); writer.writeheader(); writer.writerows(rows)
    (out / "summary.json").write_text(json.dumps(json_clean(summary), indent=2, allow_nan=False) + "\n", encoding="utf-8")
    (out / "INPUT_SHA256SUMS").write_text("".join(f"{m['sha256']}  {m['file']}\n" for m in manifest), encoding="utf-8")
    plots(captures, summary, out)
    for m in manifest:
        if digest(source / m["file"]) != m["sha256"]:
            raise RuntimeError("Input changed during analysis: " + m["file"])
    print(f"Integrity and input preservation PASS: {len(captures)} pairs, {len(manifest)} file hashes")
    print(f"Valid {summary['valid_count']}; invalid {summary['invalid_count']}; derived output: {out}")
    for m in summary["models"]:
        if m["method"] == "local50":
            print(json.dumps(m, indent=2))
    print("Review flags (not exclusions):", json.dumps(summary["review_not_exclusion"], indent=2))


if __name__ == "__main__":
    main()
