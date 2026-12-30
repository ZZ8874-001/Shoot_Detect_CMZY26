"""Draw the implemented startup sequence locally as SVG and PNG (Pillow)."""
from html import escape
from pathlib import Path
import math
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "Docs" / "Images"
WIDTH, HEIGHT = 1460, 1740
FONT = Path("C:/Windows/Fonts/msyh.ttc")
BOLD = Path("C:/Windows/Fonts/msyhbd.ttc")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    canvas = Image.new("RGB", (WIDTH, HEIGHT), "#f4f7fb")
    draw = ImageDraw.Draw(canvas)
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{HEIGHT}" '
           f'viewBox="0 0 {WIDTH} {HEIGHT}">',
           '<title>0.1.9 初始化、自检与暗场基线标定时序</title>',
           '<desc>先初始化ADC内核并实测供电，完成低速前端检查后启动连续采样，'
           '再自检和标定。CAN并行且允许离线。时间为条件和默认值，图不按比例。</desc>',
           f'<rect width="{WIDTH}" height="{HEIGHT}" fill="#f4f7fb"/>']

    def rect(x, y, w, h, fill, border="#c9d6e7", radius=15):
        draw.rounded_rectangle((x, y, x + w, y + h), radius=radius, fill=fill, outline=border, width=2)
        svg.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="{radius}" '
                   f'fill="{fill}" stroke="{border}" stroke-width="2"/>')

    def text(x, y, value, size=24, color="#253b54", bold=False):
        font = ImageFont.truetype(str(BOLD if bold else FONT), size)
        assert draw.textbbox((0, 0), value, font=font)[2] + x < WIDTH - 20, value
        draw.text((x, y), value, font=font, fill=color)
        svg.append(f'<text x="{x}" y="{y + size}" font-family="Microsoft YaHei, sans-serif" '
                   f'font-size="{size}" font-weight="{"700" if bold else "400"}" '
                   f'fill="{color}">{escape(value)}</text>')

    def arrow(x1, y1, x2, y2, color="#507b9f"):
        draw.line((x1, y1, x2, y2), fill=color, width=3)
        angle = math.atan2(y2 - y1, x2 - x1)
        points = [(x2, y2)] + [(x2 - 12 * math.cos(angle + d), y2 - 12 * math.sin(angle + d))
                              for d in (-0.45, 0.45)]
        draw.polygon(points, fill=color)
        coords = " ".join(f"{x:.1f},{y:.1f}" for x, y in points)
        svg.append(f'<path d="M{x1},{y1} L{x2},{y2}" stroke="{color}" stroke-width="3"/>')
        svg.append(f'<polygon points="{coords}" fill="{color}"/>')

    def box(y, title, lines, height=116, fill="#ffffff"):
        rect(70, y, 890, height, fill)
        text(94, y + 15, title, 26, bold=True)
        for i, line in enumerate(lines):
            text(94, y + 54 + i * 31, line, 22)
        return y + height

    text(70, 38, "初始化、自检与暗场标定", 42, "#173e64", True)
    text(72, 99, "0.1.9-analog-check  ·  非阻塞主循环  ·  时间不按比例；按实测条件推进", 23)
    end = box(160, "1  安全接管与软件上下文", ["PA6 / PA8 / PA9 尽早输出低；记录复位、芯片修订与 BOR 配置",
                                               "HAL / MX 配置；队列与回调先就绪；TIM7 保持 HAL 时基"], 126)
    arrow(515, end + 4, 515, 312)
    end = box(322, "2  电源最低条件（按板级供电拓扑）", ["本板 VDDA 经 L9 与 VDD 同源：使用 PVD，不强制等待 PVM4",
                                            "启用后留 1 ms、连续合格 2 ms；独立 VDDA 变体才增加 PVM4 门"], 126)
    arrow(515, end + 4, 515, 474)
    end = box(484, "3  ADC 内核初始化与首次校准", ["稳压器 / booster 建立 → 单端 / 差分 ADCAL → 1 µs 保护 → ADRDY",
                                                         "不等待 OPAMP、外部 20 MHz 触发时钟或 CAN"], 126)
    arrow(515, end + 4, 515, 636)
    end = box(646, "4  用 VREFINT 实测 VDDA → 正式校准 → 供电复核", ["每 20 ms 测 32 点：3.0–3.6 V；至少稳定 100 ms，极差 ≤10 mV",
                                                                      "确认供电后正式校准两种模式；正常启动共 4 次 ADCAL"], 126)
    arrow(515, end + 4, 515, 798)
    end = box(808, "5  低速模拟检查（此时尚未启动正式 DMA）", ["保留 Follower / DAC；测 PA0、PA1、VREFINT 与 CH5 差分",
                                                                   "参考连续 5 组稳定；检查削顶及共模 VDDA/2 ±180 mV"], 126)
    arrow(515, end + 4, 515, 960)
    end = box(970, "6  外部时钟合格 → 连续 DMA → 采样链自检", ["2 个 10 ms 窗口验证 100 kHz ±10%；DMA 先装好，触发最后启动",
                                                                  "CH5 差分；首组丢弃；采样自检至少 20 ms，无新增错误"], 126)
    arrow(515, end + 4, 515, 1122)
    end = box(1132, "7  暗场基线与噪声标定", ["约定开机空管、发射关闭；10 窗口，每窗至少 10,000 点",
                                                     "只用最终校验通过的切片摘要；检查削顶、均值漂移与噪声变化",
                                                     "提交前复核供电、采样段及配置代次；不设绝对噪声上限"], 158)
    arrow(515, end + 4, 515, 1316)
    box(1326, "8  DARK_READY", ["hardware_ready = 1    analog_ready = 1    dark_cal_valid = 1",
                                "measurement_ready = 0：仍未验证有光检测与测速"], 126, "#e4f3ed")

    rect(1010, 322, 380, 288, "#e8effb")
    text(1032, 341, "CAN 独立并行启动", 26, bold=True)
    for i, line in enumerate(["请求同步 → INAK/SLAK 确认", "1 s 超时保存证据，继续观察", "允许离线；迟到同步后恢复", "不阻止本地 ADC / 暗场标定", "CAN MX 失败仅降级通信"]):
        text(1032, 392 + 37 * i, line, 21)
    arrow(960, 225, 1002, 385)

    rect(1010, 808, 380, 288, "#fff0df", "#e3c18d")
    text(1032, 827, "等待 / 宏旁路分支", 26, bold=True)
    for i, line in enumerate(["默认：检查 + 标定共 30 s", "旁路=1：一帧诊断后进 RAW", "仍检查供电 / 时钟 / DMA", "analog_ready / 暗场均为 0", "未满足项留存于 s_app"]):
        text(1032, 878 + 37 * i, line, 21)
    arrow(960, 867, 1002, 867, "#b48642")

    rect(1010, 1132, 380, 320, "#edf0f5")
    text(1032, 1151, "维护、停止与恢复", 26, bold=True)
    for i, line in enumerate(["立即撤销旧标定的适用状态", "普通诊断不重复硬件校准", "维护恢复建立新采样段", "显式确认空管后才重新标定", "显式开启发射会取消暗标定", "DAC 保持开启"]):
        text(1032, 1202 + 37 * i, line, 21)

    rect(70, 1500, 1320, 166, "#ffffff")
    text(94, 1517, "边界与验证状态", 26, bold=True)
    text(94, 1560, "本图由本地 Python + Pillow 生成，表示已实现的软件依赖；当前电脑未连接板卡或调试器。", 22)
    text(94, 1595, "硬件上电波形、模拟稳定阈值与最坏执行时间待台架验证；复位保持期 EN/DIM 电平需实测。", 22)
    svg.append("</svg>")
    (OUT / "Initialization_Timing.svg").write_text("\n".join(svg), encoding="utf-8")
    canvas.save(OUT / "Initialization_Timing.png")
    print(OUT / "Initialization_Timing.svg")
    print(OUT / "Initialization_Timing.png")


if __name__ == "__main__":
    main()
