"""Budget ramp duration under an explicit first-order, linear optical-envelope assumption."""
from pathlib import Path
import csv
import math
import re
import numpy as np
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager

ROOT = Path(__file__).resolve().parents[1]
# 2026-12-31 23:55:05 Watch快照的失败候选，不是经验证的一阶参数。
EVIDENCE = (("开光", 53646, 59497792, 2548, "ramp_on_ms"),
            ("关光", 59641, 24634886, 2443, "ramp_off_ms"))
VDDA_MV = 3306
EXAMPLE_DELAY_S = 0.003  # 1kHz最终装载保护约2ms + 尾部消隐1ms；并非光学延迟测量。


def main():
    # 历史0.4.0试验的参数，0.5.0已删除斜坡API；不从现行源码重解释旧预算。
    config = {"ramp_on_ms": 300, "ramp_off_ms": 150, "pwm_period_us": 1000, "min_snr": 12}
    output = ROOT / "Docs/Images"
    output.mkdir(parents=True, exist_ok=True)
    font = Path("C:/Windows/Fonts/msyh.ttc")
    font_manager.fontManager.addfont(str(font))
    plt.rcParams.update({"font.family": font_manager.FontProperties(fname=str(font)).get_name(),
                         "axes.unicode_minus": False, "svg.fonttype": "none", "font.size": 11})
    fig, axes = plt.subplots(1, 2, figsize=(13, 5.5), layout="constrained", facecolor="#f7f9fc")
    fig.suptitle("PWM斜坡时长预算：候选一阶模型 + 理想线性光强包络", fontsize=17)
    rows = []
    for ax, (label, tau_us, amplitude_q16, noise_q8, parameter) in zip(axes, EVIDENCE):
        tau = tau_us / 1e6
        amplitude = amplitude_q16 / 65536
        noise = noise_q8 / 256
        duration = np.linspace(0.05, 1.0, 951)
        factor = -np.expm1(-duration / tau) * tau / duration
        tail = amplitude * factor * math.exp(-EXAMPLE_DELAY_S / tau)
        ax.plot(duration * 1000, tail * VDDA_MV / 2048, color="#246c91", lw=2)
        gate = config["min_snr"] * noise * VDDA_MV / 2048
        ax.axhline(gate, color="#a65f29", ls="--", label=f"现有幅度门约 {gate:.0f} mV")
        ax.axvline(1000, color="#9ca6b6", ls=":")
        for ms in (config[parameter], 1000):
            ratio = -math.expm1(-(ms / 1000) / tau) * tau / (ms / 1000)
            codes = amplitude * ratio * math.exp(-EXAMPLE_DELAY_S / tau)
            mv = codes * VDDA_MV / 2048
            rows.append((label, ms, tau_us, amplitude, noise, ratio, codes, mv, codes / noise))
            ax.scatter(ms, mv, color="#163d63", zorder=3)
            ax.annotate(f"{ms} ms → {mv:.0f} mV", (ms, mv), xytext=(-110 if ms == 1000 else 12, 12),
                        textcoords="offset points", color="#163d63")
        ax.set(title=f"{label}：候选 τ = {tau_us/1000:.3f} ms",
               xlabel="包络斜坡时长（ms）", ylabel="斜坡结束后3ms的预计尾部幅度（mV）",
               xlim=(50, 1050), ylim=(0, 700))
        ax.grid(alpha=0.2)
        ax.spines[["top", "right"]].set_visible(False)
        ax.legend(frameon=False, loc="upper right")
    fig.supxlabel("原始阶跃拟合未通过；本图用于选择试验初值，不能证明PWM平均光强线性或瞬时ADC共模合格。", fontsize=10)
    for extension in ("png", "svg"):
        path = output / f"Ramp_Duration_Budget.{extension}"
        fig.savefig(path, dpi=150)
        print(path)
    plt.close(fig)
    build = ROOT / "release/pwm-ramp-tail-v0.4.0/.build"
    build.mkdir(parents=True, exist_ok=True)
    with (build / "ramp_duration_budget.csv").open("w", newline="", encoding="utf-8-sig") as stream:
        writer = csv.writer(stream)
        writer.writerow(("direction", "ramp_ms", "candidate_tau_us", "step_amplitude_codes", "noise_codes",
                         "ramp_factor", "tail_codes_after_3ms", "tail_mv_after_3ms", "snr"))
        writer.writerows(rows)
    for row in rows:
        print(f"{row[0]} {row[1]}ms: tail={row[7]:.3f}mV, SNR={row[8]:.3f}")


if __name__ == "__main__":
    main()
