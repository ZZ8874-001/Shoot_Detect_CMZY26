"""Synthetic design checks for a single photogate. No measured shot data or firmware changes.

Run with Python 3 and numpy. Use --plot to refresh the figure (matplotlib required).
"""
import argparse
import math
from pathlib import Path

import numpy as np


FS = 100_000
DT_US = 1e6 / FS
DIAMETER_MM = 17.0
PERIOD_MS = 20.0
BLOCK_MS = 17.0
TAU_MS = 55.0  # hypothetical high-pass response, not a fitted device constant
RISE_US = (3, 10, 20, 40)
TRIALS = 10_000
SEED = 432


def scale_check():
    """Exact adjacent-mean differences for a linear ramp and 100 Hz sinusoidal pickup."""
    # 1.5 mm transition at 1 m/s. Use midpoints to sample both halves symmetrically.
    n = np.arange(-128, 128) + 0.5
    ramp = 160 * np.clip(0.5 + n / (0.0015 * FS), 0, 1)
    sine = 40 * np.sin(2 * np.pi * 100 * n / FS)
    print("W   ramp_codes  white_noise_sd  sine_peak_codes  ramp/sd  sine/sd")
    for w in (4, 16, 64):
        def change(x):
            return x[128:128+w].mean() - x[128-w:128].mean()
        sigma = 10 * math.sqrt(2 / w)
        a, b = change(ramp), change(sine)
        print(f"{w:2} {a:11.2f} {sigma:15.2f} {b:16.2f} {a/sigma:8.2f} {b/sigma:8.2f}")


def burst(start, periods):
    """Exact rectangular-pulse response of H(s)=s*tau/(1+s*tau)."""
    t = np.arange(round(periods * PERIOD_MS * FS / 1000)) * (1000 / FS)
    y = np.empty_like(t)
    for i in range(periods):
        local = t - i * PERIOD_MS
        on = (local >= 0) & (local < BLOCK_MS)
        off = (local >= BLOCK_MS) & (local < PERIOD_MS)
        y[on] = start * np.exp(-local[on] / TAU_MS)
        tail = start * math.exp(-BLOCK_MS / TAU_MS) - 1
        y[off] = tail * np.exp(-(local[off] - BLOCK_MS) / TAU_MS)
        start = 1 + tail * math.exp(-(PERIOD_MS - BLOCK_MS) / TAU_MS)
    return t, y, start


def local_edge(y, direction):
    """One isolated candidate per row. Estimate edges without using the true crossing times."""
    rows = np.arange(len(y))
    w = 4
    sums = np.pad(np.cumsum(y, axis=1), ((0, 0), (1, 0)))
    change = sums[:, 2*w:] - 2 * sums[:, w:-w] + sums[:, :-2*w]
    # k is the index of the first sample in the right window.
    k = w + np.argmax(direction * change, axis=1)
    valid = (k >= 7) & (k + 6 < y.shape[1])
    k = np.clip(k, 7, y.shape[1] - 7)
    offsets = np.array([-7, -6, -5, 4, 5, 6])
    levels = y[rows[:, None], k[:, None] + offsets]
    half = np.mean(levels, axis=1, keepdims=True)
    valid &= direction * (levels[:, 3:].mean(axis=1) - levels[:, :3].mean(axis=1)) > 0
    j = k[:, None] + np.arange(-3, 2)
    left = direction * (y[rows[:, None], j] - half)
    right = direction * (y[rows[:, None], j + 1] - half)
    mask = (left <= 0) & (right > 0)
    valid &= mask.sum(axis=1) == 1
    idx = (rows, mask.argmax(axis=1))
    a, b = left[idx], right[idx]
    fraction = np.divide(-a, b - a, out=np.zeros_like(a), where=valid)
    return j[idx] + 1, j[idx] + fraction, valid


def phase_test():
    """Compare integer and fractional timestamps on exactly the same synthetic pulses."""
    rng = np.random.default_rng(SEED)
    speed = rng.uniform(90, 100, (TRIALS, 1))
    entry = 140 + rng.uniform(0, DT_US, (TRIALS, 1))
    width = DIAMETER_MM * 1000 / speed
    t = np.arange(50) * DT_US - entry
    noise = rng.normal(0, 10, t.shape)
    results = []
    for rise in RISE_US:
        # Difference of two sigmoid transitions with a 10-90% rise/fall time in us.
        g = math.log(9) / rise
        signal = (np.tanh(g * t) - np.tanh(g * (t - width))) / 2
        y = np.rint(2048 + 160 * signal + noise)
        i0, f0, ok0 = local_edge(y, 1)
        i1, f1, ok1 = local_edge(y, -1)
        ok = ok0 & ok1 & (f1 > f0)
        stats = []
        for estimated in (i1 - i0, f1 - f0):
            ratio = width[ok, 0] / (estimated[ok] * DT_US)
            stats.append(np.percentile(np.abs(ratio - 1) * 100, 95))
        results.append((rise, int(ok.sum()), *stats))
    return results


def plot(steady, results):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    from matplotlib import font_manager

    fonts = {f.name for f in font_manager.fontManager.ttflist}
    for name in ("Microsoft YaHei", "Noto Sans CJK SC", "PingFang SC", "SimHei"):
        if name in fonts:
            plt.rcParams["font.family"] = name
            break
    plt.rcParams.update({"axes.unicode_minus": False, "font.size": 11, "text.color": "#1d3149",
                         "axes.labelcolor": "#43556a", "xtick.color": "#43556a", "ytick.color": "#43556a"})
    fig, (a, b) = plt.subplots(1, 2, figsize=(12.6, 4.7))
    fig.subplots_adjust(left=.071, right=.978, top=.77, bottom=.23, wspace=.27)
    teal, blue, rust = "#007e78", "#4d6a9c", "#bb552a"
    for ax in (a, b):
        ax.spines[:].set_visible(False)
        ax.set_axisbelow(True)
        ax.tick_params(length=0, pad=6)
        ax.grid(axis="y", color="#dce4ec", lw=.8)
    a.set_title("1 m/s、50 Hz 连发时的基线变化", loc="left", pad=35, fontweight="bold")
    for start, label, color in ((1.0, "从静息开始", blue), (steady, "周期稳态", teal)):
        t, y, _ = burst(start, 2)
        a.plot(t, y, color=color, linewidth=2, label=label)
    a.axhline(.5, color=rust, ls="--", lw=1.3)
    a.text(1, .56, "固定门限 0.5 A", color=rust, fontsize=10)
    a.text(1, -.48, "稳态遮光起点约 %.2f A" % steady, color=teal, fontsize=10)
    a.set(xlim=(0, 40), ylim=(-1, 1.1), xticks=[0, 10, 17, 20, 30, 37, 40],
          xlabel="时间 (ms)", ylabel="相对初始阶跃幅度 A")
    a.legend(ncol=2, frameon=False, loc="lower left", bbox_to_anchor=(0, 1.0), fontsize=9)
    b.set_title("90–100 m/s 时的采样相位与噪声影响", loc="left", pad=35, fontweight="bold")
    x = np.arange(len(results))
    for offset, col, color, label in ((-.19, 2, blue, "整点计时"), (.19, 3, teal, "局部 50% 线性插值")):
        bars = b.bar(x + offset, [r[col] for r in results], .36, color=color, label=label)
        b.bar_label(bars, fmt="%.2f", padding=2, fontsize=10)
    b.set(xticks=x, xticklabels=[str(r[0]) for r in results], ylim=(0, 7),
          xlabel="单边沿 10%–90% 过渡时间 (µs)", ylabel="速度绝对相对误差 P95 (%)")
    b.legend(ncol=2, frameon=False, loc="lower left", bbox_to_anchor=(0, 1.0), fontsize=9)
    fig.text(.02, .035, "合成模型  |  左图假设一阶高通 τ = 55 ms，矩形遮光 17 ms。右图假设有效长度已知，幅度 / 噪声 = 16，"
             "每组 10,000 次，仅统计可定位的候选。", color="#51647b", fontsize=10)
    path = Path(__file__).resolve().parents[1] / "Docs" / "Images" / "Photogate_Design_Checks.png"
    fig.savefig(path, dpi=160, facecolor="white")
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plot", action="store_true")
    args = parser.parse_args()
    steady = -math.expm1(-(PERIOD_MS - BLOCK_MS) / TAU_MS) / -math.expm1(-PERIOD_MS / TAU_MS)
    assert math.isclose(burst(steady, 1)[2], steady, abs_tol=1e-12)
    assert math.isclose(burst(1.0, 100)[2], steady, abs_tol=1e-12)
    print("speed_m/s  width_us  samples  1_tick_pct  time_for_1pct_us")
    for v in (1, 10, 30, 50, 100):
        width = DIAMETER_MM * 1000 / v
        print(f"{v:5} {width:13.2f} {width/DT_US:8.2f} {100*DT_US/width:10.3f} {width/100:12.3f}")
    chord = math.sqrt(DIAMETER_MM**2 - 4 * 1.5**2)
    print(f"offset 1.5 mm: chord {chord:.4f} mm, speed bias {100*(DIAMETER_MM/chord-1):.3f}%")
    decay = math.exp(-BLOCK_MS / TAU_MS)
    print(f"normalized block: first 1 -> {decay:.4f}, steady {steady:.4f} -> {steady*decay:.4f}, "
          f"gap {steady*decay-1:.4f} -> {steady-1:.4f}")
    scale_check()
    results = phase_test()
    print(f"rise_us valid/{TRIALS}  p95_abs_speed_error_pct (integer, interpolated)")
    for rise, count, integer, fractional in results:
        print(f"{rise:5} {count:10} {integer:13.3f} {fractional:12.3f}")
    if args.plot:
        plot(steady, results)


if __name__ == "__main__":
    main()
