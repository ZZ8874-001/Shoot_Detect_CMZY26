"""Local flow chart and explicitly synthetic response examples; never reads board logs."""
from pathlib import Path
import numpy as np
import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "Docs" / "Images"


def main():
    font = Path("C:/Windows/Fonts/msyh.ttc")
    font_manager.fontManager.addfont(str(font))
    plt.rcParams.update({"font.family": font_manager.FontProperties(fname=str(font)).get_name(),
                         "axes.unicode_minus": False, "font.size": 12,
                         "svg.fonttype": "none"})
    fig = plt.figure(figsize=(14, 10), facecolor="#f6f8fc", layout="constrained")
    grid = fig.add_gridspec(4, 1, height_ratios=(1.0, 2.1, 2.1, 0.65))
    fig.suptitle("PWM斜坡后双向恢复尾部标定 · 0.4.0", fontsize=23, fontweight="bold", color="#183b60")
    flow = fig.add_subplot(grid[0]); flow.axis("off")
    labels = ["有光静态通过\n发射 100%", "23 缓降 → 19 尾部拟合\n20 暗场复核",
              "24 缓升 → 21 尾部拟合\n22 有光复核", "18 READY\n恢复 100% 发射"]
    for i, label in enumerate(labels):
        x = 0.12 + i * 0.25
        flow.text(x, 0.5, label, ha="center", va="center", transform=flow.transAxes,
                  bbox={"boxstyle": "round,pad=0.7", "fc": "#e5edf9", "ec": "#a7bfdc"}, fontsize=12)
        if i:
            flow.annotate("", xy=(x - 0.105, 0.5), xytext=(x - 0.145, 0.5), xycoords="axes fraction",
                          arrowprops={"arrowstyle": "->", "color": "#385b83", "lw": 2})
    t = np.linspace(0, 1, 1001)
    for row, title, tau, ramp, amplitude, base, color in [
        (1, "正向 = 300 ms 缓升 → 恒定开光尾部", 0.12, 0.30, 400, 2080, "#126b93"),
        (2, "反向 = 150 ms 缓降 → 恒定关光尾部", 0.08, 0.15, -300, 2048, "#a95d27"),
    ]:
        ax = fig.add_subplot(grid[row]); ax.set_facecolor("white")
        y = base + amplitude * tau / ramp * -np.expm1(-np.minimum(t, ramp)/tau) * np.exp(-np.maximum(t-ramp, 0)/tau)
        tail_amplitude = amplitude * tau / ramp * -np.expm1(-ramp/tau)
        ax.axvspan(0, ramp*1000, color="#e4eaf1", label="斜坡段：不作指数尾部拟合")
        ax.plot(t * 1000, y, color=color, lw=2.5, label="合成平均包络响应")
        ax.axhline(base, color="#7c8b9e", ls="--", lw=1.2, label="拟合末态 B")
        ax.scatter([(ramp+tau)*1000], [base + tail_amplitude / np.e], color=color, zorder=4)
        ax.axvline((ramp+tau)*1000, color=color, alpha=0.45, ls=":")
        ax.annotate(f"尾部示意 τ = {tau * 1000:.0f} ms\ny − B = A_tail / e",
                    xy=((ramp+tau)*1000, base + tail_amplitude / np.e),
                    xytext=((ramp+tau)*1000+100, base + tail_amplitude * 0.72),
                    arrowprops={"arrowstyle": "->", "color": color}, color=color)
        ax.set(title=title, xlabel="斜坡开始后时间（ms，局部示意）", ylabel="合成包络（ADC码）", xlim=(0, 1000))
        ax.grid(alpha=0.18); ax.spines[["top", "right"]].set_visible(False)
        ax.legend(loc="upper right" if amplitude > 0 else "lower right", frameon=False)
    footer = fig.add_subplot(grid[3]); footer.axis("off")
    footer.text(0.01, 0.95,
                "图中波形和 τ 为理想线性包络合成示例，不是实板测量，也未画出实际PWM电流纹波。\n"
                "输出固定后每方向记录 30 s；尾部拟合 B + A_tail·exp(−t/τ)，保持同一连续 DMA 段。\n"
                "结果：s_hpcal.forward / reverse.tau_us；整对有效：s_hpcal.valid = 1；检测算法仍未启用。",
                va="top", color="#354b66", fontsize=11)
    OUT.mkdir(parents=True, exist_ok=True)
    for ext in ("png", "svg"):
        path = OUT / f"Highpass_Calibration.{ext}"
        fig.savefig(path, dpi=140, facecolor=fig.get_facecolor())
        print(path)
    plt.close(fig)


if __name__ == "__main__":
    main()
