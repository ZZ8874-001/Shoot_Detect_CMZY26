"""Draw the implemented startup sequence locally as SVG and PNG (Pillow)."""
from html import escape
from pathlib import Path
import math
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "Docs" / "Images"
WIDTH, HEIGHT = 1460, 2390
FONT = Path("C:/Windows/Fonts/msyh.ttc")
BOLD = Path("C:/Windows/Fonts/msyhbd.ttc")


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    canvas = Image.new("RGB", (WIDTH, HEIGHT), "#f4f7fb")
    draw = ImageDraw.Draw(canvas)
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{WIDTH}" height="{HEIGHT}" '
           f'viewBox="0 0 {WIDTH} {HEIGHT}">',
           '<title>0.5.1 静态启动、显式阶跃校准与Flash维护</title>',
           '<desc>先初始化ADC内核并实测供电，完成低速前端检查后启动连续采样，'
           '暗场后100%点亮并完成有光静态标定，自动连续采样待命。双向τ仅显式触发，'
           'Flash保存先停流、双份提交后完整重检。CAN允许离线。图不按比例。</desc>',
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

    text(70, 38, "静态启动、显式阶跃校准与双份Flash", 42, "#173e64", True)
    text(72, 99, "0.5.1-local-decay  ·  τ任务连续采样  ·  Flash固化明确停流后重检", 23)
    end = box(160, "1  安全接管与软件上下文", ["PA6 / PA8 / PA9 尽早输出低；保留复位原因、MX 阶段与失败原因",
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
    end = box(808, "5  发射关闭：前端建立与低速模拟检查", ["Follower 建立 100 µs、DAC 建立 2 ms；测 PA0 / PA1 / VREFINT",
                                                                   "参考 5 帧稳定；CH5 差分护栏；共模 VDDA/2 ±180 mV"], 126)
    arrow(515, end + 4, 515, 960)
    end = box(970, "6  外部时钟合格 → 连续 DMA → 采样链自检", ["2 个 10 ms 窗口验证 100 kHz ±10%；DMA 先装好，触发最后启动",
                                                                  "CH5 差分；首组丢弃；采样自检至少 20 ms，无新增错误"], 126)
    arrow(515, end + 4, 515, 1122)
    end = box(1132, "7  暗场基线与噪声标定", ["约定开机空管、发射关闭；10 窗口，每窗至少 10,000 点",
                                                     "只用最终校验通过的切片摘要；检查削顶、均值漂移与噪声变化",
                                                     "提交前复核供电、采样段及配置代次；不设绝对噪声上限"], 158)
    arrow(515, end + 4, 515, 1316)
    end = box(1326, "8  暗场完成 → 停采切段 → 阶跃点亮至 100%", ["保存暗场结果到 RAM；TIM16 周期 / 高电平均为 1000 µs",
                                                                  "PA6 持续高；暗场当前适用状态撤销，结果独立保留"], 126)
    arrow(515, end + 4, 515, 1478)
    end = box(1488, "9  有光检查 → 新段采样自检 → 有光静态标定", ["有光低速检查保持发射开启；重新验证时钟与 20 ms 采样自检",
                                                                  "新段内累计 10 个稳定窗：基线、方差、RMS 和极值",
                                                                  "独立 30 s 预算；光源 / 供电 / 段 / 配置变化撤销当前结果"], 158)
    arrow(515, end + 4, 515, 1674)
    end = box(1684, "10  READY：开机到此结束，自动连续采样待命", ["无 τ 也可就绪：ready_mask = 0x3FF，pending_mask = 0",
                                                                "历史 τ 在本次静态与工况匹配后采用；背景始终重新实测",
                                                                "不自动执行双向校准、不自动写 Flash；保持 100% 发射"], 158, "#e4f3ed")
    arrow(515, end + 4, 515, 1870)
    box(1880, "仅命令15 / CAN START：显式双向阶跃校准", ["有光复核 → 关光 30 s → 暗稳态 → 开光 30 s → 有光稳态",
                                                              "沿用当前 ADC 流、段、通道、采样率；R² ≥0.90",
                                                              "本次桶均值峰谷归一化；默认允许早 / 晚段 τ 不同",
                                                              "显式失败仍提示故障灯；measurement_ready 仍为 0"], 190, "#e9edfd")

    rect(1010, 322, 380, 288, "#e8effb")
    text(1032, 341, "CAN 独立并行启动", 26, bold=True)
    for i, line in enumerate(["请求同步 → INAK/SLAK 确认", "1 s 超时保存证据，继续观察", "允许离线；迟到同步后恢复", "不阻止本地 ADC / 暗场标定", "CAN MX 失败仅降级通信"]):
        text(1032, 392 + 37 * i, line, 21)
    arrow(960, 225, 1002, 385)

    rect(1010, 808, 380, 288, "#fff0df", "#e3c18d")
    text(1032, 827, "等待与失败路径", 26, bold=True)
    for i, line in enumerate(["暗场 / 有光各有 30 s 预算", "供电 / 时钟迟到记录超时", "有光失败或取消关闭发射", "不提交不稳定 / 削顶结果", "必要条件允许时保留 RAW"]):
        text(1032, 878 + 37 * i, line, 21)
    arrow(960, 867, 1002, 867, "#b48642")

    rect(1010, 1326, 380, 320, "#edf0f5")
    text(1032, 1345, "命令16 / CAN SAVE", 26, bold=True)
    for i, line in enumerate(["有效整对 τ 才可固化", "确认空管维护，先安全停流", "A / B 独立提交标志与双CRC", "旧副本保留，新副本最后提交", "完成后回到供电 / 静态重检", "新段前清 RAM、装 DMA 自检"]):
        text(1032, 1396 + 37 * i, line, 21)

    rect(1010, 1684, 380, 354, "#edf0fc")
    text(1032, 1703, "Flash 上电只读恢复", 26, bold=True)
    for i, line in enumerate(["A：0x0801D000，6 KiB", "B：0x0801E800，6 KiB", "检查标志 / CRC / 格式 / 语义", "新槽不完整则回退旧槽", "无有效记录仍做普通静态启动", "启动期间拒绝校准 / 固化命令"]):
        text(1032, 1754 + 37 * i, line, 21)
    rect(70, 2160, 1320, 166, "#ffffff")
    text(94, 2177, "边界与验证状态", 26, bold=True)
    text(94, 2220, "本图由本地 Python + Pillow 生成，表示已实现的软件依赖；当前电脑未连接板卡或调试器。", 22)
    text(94, 2255, "实测 τ 是当前光照跨度下的等效恢复极点；模型质量与最坏执行时间仍需台架验证。", 22)
    svg.append("</svg>")
    (OUT / "Initialization_Timing.svg").write_text("\n".join(svg), encoding="utf-8")
    canvas.save(OUT / "Initialization_Timing.png")
    print(OUT / "Initialization_Timing.svg")
    print(OUT / "Initialization_Timing.png")


if __name__ == "__main__":
    main()
