#!/usr/bin/env python3
"""由 hardware/pinmap.yaml 绘制接线图，输出到 diagrams/（PNG 600 dpi + PDF + SVG）。

    python tools/draw_wiring.py

依赖：PyYAML、matplotlib。
"""
from __future__ import annotations

import logging
import sys
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib import font_manager as fm
from matplotlib.patches import Circle, FancyBboxPatch, Rectangle

sys.path.insert(0, str(Path(__file__).resolve().parent))
import gen_pinmap as gp  # noqa: E402

logging.getLogger("fontTools").setLevel(logging.ERROR)

OUT = gp.HW / "diagrams"
DPI = 600

INK = "#1F2328"
MUTE = "#8B949E"
LINE = "#D0D7DE"
PANEL = "#F6F8FA"
CLASS = {"bl": "#7B1FA2", "pwr": "#EF6C00", "gnd": "#212121", "dsi": "#1565C0",
         "tp": "#2E7D32", "ctl": "#00838F", "nc": "#B0B7BF"}

REG = "sans-serif"
BOLD = "sans-serif"


def setup_fonts() -> None:
    global REG, BOLD
    names = {f.name for f in fm.fontManager.ttflist}
    for reg, bold in (("PingFang SC", "PingFang SC Semibold"), ("Noto Sans SC", "Noto Sans SC Medium"),
                      ("Microsoft YaHei", "Microsoft YaHei"), ("SimHei", "SimHei")):
        if reg in names:
            REG, BOLD = reg, bold if bold in names else reg
            break
    plt.rcParams.update({"font.family": [REG, "DejaVu Sans"], "axes.unicode_minus": False,
                         "pdf.fonttype": 42, "svg.fonttype": "path"})


# ───────────────────────── 基础图元 ─────────────────────────
def canvas(w: float, h: float):
    fig = plt.figure(figsize=(w, h))
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, w)
    ax.set_ylim(0, h)
    ax.set_aspect("equal")
    ax.axis("off")
    return fig, ax


def save(fig, stem: str) -> None:
    OUT.mkdir(exist_ok=True)
    fig.savefig(OUT / f"{stem}.png", dpi=DPI, facecolor="white")
    fig.savefig(OUT / f"{stem}.svg", facecolor="white")
    try:
        fig.savefig(OUT / f"{stem}.pdf", facecolor="white")
    except Exception as e:  # 个别 OTF 字体无法嵌入 PDF 时不影响 PNG/SVG
        print(f"  PDF 跳过（{e.__class__.__name__}）")
    plt.close(fig)
    print("  写入", OUT / f"{stem}.png")


def box(ax, x, y, w, h, fc="white", ec=LINE, lw=1.0, r=0.10, z=1, ls="-"):
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle=f"round,pad=0,rounding_size={r}",
                                fc=fc, ec=ec, lw=lw, zorder=z, ls=ls))


def txt(ax, x, y, s, size=8, color=INK, ha="left", va="center", bold=False, z=6, bg=None, rot=0):
    kw = {}
    if bg:
        kw["bbox"] = dict(boxstyle="round,pad=0.18", fc=bg, ec="none")
    ax.text(x, y, s, fontsize=size, color=color, ha=ha, va=va, zorder=z, rotation=rot,
            fontfamily=[BOLD if bold else REG, "DejaVu Sans"], **kw)


def pad(ax, x, y, n, color=None, square=False, r=0.13, z=5):
    fc, ec, tc = (color, color, "white") if color else ("white", "#AEB6BF", MUTE)
    if square:
        ax.add_patch(Rectangle((x - r, y - r), 2 * r, 2 * r, fc=fc, ec=ec, lw=0.9, zorder=z))
    else:
        ax.add_patch(Circle((x, y), r, fc=fc, ec=ec, lw=0.9, zorder=z))
    ax.text(x, y, str(n), fontsize=5.6, color=tc, ha="center", va="center_baseline", zorder=z + 1,
            fontfamily=[BOLD, "DejaVu Sans"])


def wire(ax, pts, color, lw=2.2, z=3, halo=True, ls="-"):
    xs, ys = zip(*pts)
    if halo:
        ax.plot(xs, ys, color="white", lw=lw + 2.0, solid_capstyle="round", solid_joinstyle="round", zorder=z - 0.1)
    ax.plot(xs, ys, color=color, lw=lw, solid_capstyle="round", solid_joinstyle="round", zorder=z, ls=ls)


def tag(ax, x, y, s, color, size=6.6, z=7):
    ax.text(x, y, s, fontsize=size, color="white", ha="center", va="center_baseline", zorder=z,
            fontfamily=[BOLD, "DejaVu Sans"], bbox=dict(boxstyle="round,pad=0.22", fc=color, ec="white", lw=0.8))


def dot(ax, x, y, color, r=0.05, z=6):
    ax.add_patch(Circle((x, y), r, fc=color, ec=color, lw=0, zorder=z))


def ground(ax, x, y, direction=1, color=None, z=4):
    """水平引出的接地符号，direction=+1 向右，-1 向左。"""
    c = color or CLASS["gnd"]
    for i, hgt in enumerate((0.085, 0.055, 0.025)):
        xx = x + direction * i * 0.04
        ax.plot([xx, xx], [y - hgt, y + hgt], color=c, lw=1.1, zorder=z, solid_capstyle="butt")


def title(ax, h, main, sub):
    txt(ax, 0.6, h - 0.55, main, size=17, bold=True)
    txt(ax, 0.6, h - 0.92, sub, size=8, color=MUTE)


def net_color(d, net):
    return (d["rails"].get(net) or d["signals"][net])["color"]


def stamp(d):
    m = d["meta"]
    return f"{m['hw_rev']} · {m['updated']} · 由 pinmap.yaml 生成 · 未经实物验证"


# ───────────────────────── 图 2：传感器线束 ─────────────────────────
def fig_sensor(d):
    W, H = 16.0, 11.3
    fig, ax = canvas(W, H)
    title(ax, H, "传感器线束接线图", stamp(d))
    conns = d["connectors"]
    pos: dict[str, tuple[float, float]] = {}
    P = 0.42

    # ── 主板 J4 ──
    xo, xe, y0 = 2.45, 2.95, 9.0
    box(ax, 0.6, 1.9, 3.75, 7.6, fc=PANEL)
    txt(ax, 0.8, 9.72, "主板 J4", size=11, bold=True)
    txt(ax, 1.62, 9.72, "2×17 · 2.54 mm · 方形焊盘为 1 脚", size=7.2, color=MUTE)
    used = {}
    for w in d["wires"]:
        for ref in (w["from"], w["to"]):
            c, p = gp.split_ref(ref)
            if c == "MB.J4":
                used[p] = w["net"]
    for pin, label in conns["MB.J4"]["pins"].items():
        row = (pin - 1) // 2
        y = y0 - row * P
        odd = pin % 2 == 1
        x = xo if odd else xe
        pos[f"MB.J4.{pin}"] = (x, y)
        col = net_color(d, used[pin]) if pin in used else None
        pad(ax, x, y, pin, color=col, square=(pin == 1))
        on = pin in used
        txt(ax, x - 0.24 if odd else x + 0.24, y, label.replace("VIN_5V", "5V").replace("+3V3", "3V3"),
            size=7.4, color=INK if on else "#A7AFB8", ha="right" if odd else "left", bold=on,
            bg=PANEL if on and not odd else None, z=8)

    # ── 分线板 ──
    bx, bw = 6.75, 3.6
    box(ax, bx, 0.3, bw, 9.45, fc="#FFFDF5", ec="#D9C98A", lw=1.1)
    txt(ax, bx + 0.15, 9.97, "分线板", size=11, bold=True)
    txt(ax, bx + 0.95, 9.97, "2.54 mm 洞洞板 · 竖线为焊接连通", size=7.2, color=MUTE)
    bars = {"P5V": 7.75, "GND": 8.2, "P3V3": 8.65, "SDA": 9.1, "SCL": 9.55}
    bar_name = {"P5V": "5V", "GND": "GND", "P3V3": "3V3", "SDA": "SDA", "SCL": "SCL"}
    for net, x in bars.items():
        ax.plot([x, x], [0.5, 9.38], color=net_color(d, net), lw=2.6, zorder=2, solid_capstyle="round")
        txt(ax, x, 9.55, bar_name[net], size=6.8, color=net_color(d, net), ha="center", bold=True)
    xl, xr = 7.0, 10.1
    tops = {"P1": 7.32, "P2": 9.1, "P3": 6.7, "P4": 4.72, "P5": 2.74}
    for hdr, top in tops.items():
        left = hdr == "P1"
        x = xl if left else xr
        txt(ax, x, top + 0.27, hdr, size=7.2, bold=True, ha="center", color="#7A6A2B")
        for pin, net in conns[f"BRK.{hdr}"]["pins"].items():
            y = top - (pin - 1) * P
            pos[f"BRK.{hdr}.{pin}"] = (x, y)
            c = net_color(d, net)
            ax.plot([x, bars[net]], [y, y], color=c, lw=1.5, zorder=3, solid_capstyle="round")
            dot(ax, bars[net], y, c)
            pad(ax, x, y, pin, color=c)
    # 可选件
    def cap(xa, xb, y, name, fit=True):
        xm = (xa + xb) / 2
        c = INK if fit else MUTE
        ax.plot([xa, xm - 0.035], [y, y], color=c, lw=1.0, zorder=4)
        ax.plot([xm + 0.035, xb], [y, y], color=c, lw=1.0, zorder=4)
        for xx in (xm - 0.035, xm + 0.035):
            ax.plot([xx, xx], [y - 0.085, y + 0.085], color=c, lw=1.4, zorder=4)
        txt(ax, xm, y + 0.17, name, size=5.8, ha="center", color=c)

    def res(xa, xb, y, name, side=False):
        xm = (xa + xb) / 2
        ax.plot([xa, xm - 0.11], [y, y], color=MUTE, lw=1.0, zorder=4, ls=(0, (2, 1.5)))
        ax.plot([xm + 0.11, xb], [y, y], color=MUTE, lw=1.0, zorder=4, ls=(0, (2, 1.5)))
        ax.add_patch(Rectangle((xm - 0.11, y - 0.05), 0.22, 0.10, fc="#FFFDF5", ec=MUTE, lw=1.0, zorder=5, ls=(0, (2, 1.5))))
        if side:
            txt(ax, xb + 0.1, y, name, size=5.8, color=MUTE)
        else:
            txt(ax, xm, y + 0.16, name, size=5.8, ha="center", color=MUTE)

    cap(bars["P5V"], bars["GND"], 1.02, "C2")
    cap(bars["GND"], bars["P3V3"], 1.02, "C1")
    res(bars["P3V3"], bars["SDA"], 1.02, "R1")
    res(bars["P3V3"], bars["SCL"], 0.7, "R2", side=True)
    for net, yy in (("P5V", 1.02), ("GND", 1.02), ("P3V3", 1.02), ("P3V3", 0.7)):
        dot(ax, bars[net], yy, net_color(d, net), r=0.04)
    txt(ax, bx + 0.15, 0.13, "C1 / C2 10 µF 焊　R1 / R2 4.7 kΩ 预留不焊", size=6.6, color=MUTE)

    # ── 传感器模块 ──
    mx = 12.6
    dev = {x["name"]: x for x in d["i2c"]["sensor"]["devices"]}
    mods = [("SPS30.CN", "P2", "SPS30", "颗粒物 · ZHR-5 1.5 mm"), ("SCD41.JP", "P3", "SCD41", "CO₂ · 红板 4 孔"),
            ("SHT40.JP", "P4", "SHT40", "温湿度 · 红板 4 孔"), ("SGP41.H", "P5", "SGP41", "VOC / NOx · 紫板 4 孔")]
    for conn, hdr, name, sub in mods:
        pins = conns[conn]["pins"]
        top = tops[hdr]
        bot = top - (len(pins) - 1) * P
        box(ax, mx - 0.3, bot - 0.32, 3.15, top - bot + 0.64, fc=PANEL)
        for pin, label in pins.items():
            y = top - (pin - 1) * P
            pos[f"{conn}.{pin}"] = (mx, y)
            txt(ax, mx + 0.24, y, label, size=7.6, bold=True)
        cy = (top + bot) / 2
        rail = dev[name]["rail"]
        txt(ax, mx + 1.5, cy + 0.26, name, size=12.5, bold=True)
        txt(ax, mx + 1.5, cy - 0.04, sub, size=6.8, color=MUTE)
        txt(ax, mx + 1.5, cy - 0.30, f"0x{dev[name]['addr']:02X}", size=7.4, color=INK)
        txt(ax, mx + 1.95, cy - 0.30, f"{d['rails'][rail]['volts']:g} V 供电", size=7.4, color=net_color(d, rail), bold=True)

    # ── 导线 ──
    chan = {"A1": 6.15, "A2": 5.85, "A3": 5.55, "A4": 5.25, "A5": None, "A6": 5.25}
    for w in d["wires"]:
        c = net_color(d, w["net"])
        a, b = pos[w["from"]], pos[w["to"]]
        fc_, fp_ = gp.split_ref(w["from"])
        if fc_ == "MB.J4":
            pts = [a]
            y = a[1]
            if fp_ % 2 == 1:                       # 奇数脚：从两列之间绕出
                y = a[1] - P / 2 if w["id"] != "A6" else a[1] + P / 2
                pts += [(2.70, a[1]), (2.70, y)]
            x = chan[w["id"]]
            if x is None or abs(y - b[1]) < 1e-6:
                pts += [b]
            else:
                pts += [(x, y), (x, b[1]), b]
            wire(ax, pts, c)
            tag(ax, 6.46, b[1], w["id"], c)
        else:
            wire(ax, [a, b], c, ls="-")
            tag(ax, 11.3, a[1], w["id"], c)
        tc, tp = gp.split_ref(w["to"])
        tnet = conns[tc]["pins"][tp]
        if not tc.startswith("BRK."):
            pad(ax, b[0], b[1], tp, color=c)
            if tnet == "SEL":
                txt(ax, b[0] + 0.6, b[1], "接地 = I²C", size=6.4, color=MUTE)

    # ── 图例 ──
    lx, ly = 0.75, 1.42
    items = [("P5V", "红 5 V"), ("GND", "黑 GND"), ("P3V3", "橙 3.3 V"), ("SDA", "蓝 SDA"), ("SCL", "黄 SCL")]
    for i, (net, name) in enumerate(items):
        x = lx + i * 0.74
        ax.plot([x, x + 0.22], [ly, ly], color=net_color(d, net), lw=3.0, solid_capstyle="round", zorder=3)
        txt(ax, x + 0.28, ly, name.split(" ", 1)[0], size=7, bold=True)
        txt(ax, x + 0.28, ly - 0.2, name.split(" ", 1)[1], size=6.2, color=MUTE)
    txt(ax, lx, 0.82, "A / C / D / E　杜邦母-母，约 10 cm，按图示线色", size=7, color=INK)
    txt(ax, lx, 0.58, "B　SPS30 配套 5 线成品线，只认针位不认线色", size=7, color=INK)
    txt(ax, 12.3, 0.82, "SCD41、SHT40、SGP41 只能接 3.3 V", size=8.2, bold=True, color=net_color(d, "P3V3"))
    txt(ax, 12.3, 0.56, "5 V 仅到 SPS30 的 1 脚", size=7.4, color=net_color(d, "P5V"), bold=True)
    save(fig, "02_sensor_harness")


# ───────────────────────── 图 3：屏幕 30Pin 链路 ─────────────────────────
def net_class(net: str) -> str:
    if net.startswith("VLED"):
        return "bl"
    if net == "+3V3":
        return "pwr"
    if net == "GND":
        return "gnd"
    if net.startswith("DSI_"):
        return "dsi"
    if net.startswith("TP_"):
        return "tp"
    if net.startswith("LCD_"):
        return "ctl"
    return "nc"


# 转接板内部走线：每个网络独占一条竖直通道，横线只走在各自的针行上，任何两条线都不会重合。
# ROUTE_ORDER 为通道从左到右的顺序；同一行上「左侧出线的网络」必须排在「右侧进线的网络」左边。
# 背光负极同时与触摸、DSI 互相约束，单通道无解，故拆成左右两条通道，在第 3、4 行之间横向过渡。
ROUTE_ORDER = ["VLED-@L", "TP_INT", "TP_SDA", "TP_SCL", "TP_RST", None,
               "DSI_CLK_N", "DSI_CLK_P", "DSI_D1_N", "DSI_D1_P", "DSI_D0_N", "DSI_D0_P", None,
               "LCD_TE", "LCD_RST", "VLED-@R", "VLED+"]
ROUTE_JOG_AFTER_ROW = {"VLED-": 3}


def route_adapter(ax, pairs, yy, pitch, xi, xo, lw=1.6):
    lo, hi = xi + 0.85, xo - 1.05
    steps, pos = 0.0, {}
    for item in ROUTE_ORDER:
        if item is None:
            steps += 0.7
        else:
            pos[item] = steps
            steps += 1.0
    span = max(pos.values())
    chan = {k: lo + v / span * (hi - lo) for k, v in pos.items()}

    hsegs, vsegs, dots = [], [], []          # (y, x1, x2, net) / (x, y1, y2, net) / (x, y, net)
    for net, (left, right) in pairs.items():
        if net in ROUTE_JOG_AFTER_ROW:
            xl, xr = chan[net + "@L"], chan[net + "@R"]
            yj = yy(ROUTE_JOG_AFTER_ROW[net]) - pitch / 2
            groups = ((xl, left, True), (xr, right, False))
            hsegs.append((yj, xl, xr, net))
        else:
            if net not in chan:
                raise SystemExit(f"转接板走线：网络 {net} 不在 ROUTE_ORDER 中，请补充通道顺序")
            xl = xr = chan[net]
            yj = None
            groups = ((xl, left + [], True), (xr, right + [], False))
        ys_all = [yy(n) for n in left + right] + ([yj] if yj is not None else [])
        for x, pins, is_left in groups:
            ys = [yy(n) for n in pins]
            span_y = ys_all if xl == xr else ys + [yj]
            y1, y2 = min(span_y), max(span_y)
            if (x, y1, y2, net) not in vsegs:
                vsegs.append((x, y1, y2, net))
            for y in ys:
                hsegs.append((y, xi, x, net) if is_left else (y, x, xo, net))
                if y1 + 1e-6 < y < y2 - 1e-6:
                    dots.append((x, y, net))

    # 自检：同一行的横线不得重叠，竖线不得同列
    for a in range(len(hsegs)):
        for b in range(a + 1, len(hsegs)):
            ya, a1, a2, na = hsegs[a]
            yb, b1, b2, nb = hsegs[b]
            if na != nb and abs(ya - yb) < 1e-6 and min(a2, b2) - max(a1, b1) > -0.05:
                raise SystemExit(f"转接板走线：{na} 与 {nb} 在同一行重叠，请调整 ROUTE_ORDER")
    xs = sorted(v[0] for v in vsegs)
    if any(q - p_ < 0.12 for p_, q in zip(xs, xs[1:])):
        raise SystemExit("转接板走线：竖直通道过密")

    for x, y1, y2, net in vsegs:
        ax.plot([x, x], [y1, y2], color=CLASS[net_class(net)], lw=lw, zorder=3, solid_capstyle="round")
    for y, x1, x2, net in hsegs:              # 横线压在竖线上方并留白，交叉处竖线断开 = 不相连
        ax.plot([x1 + 0.06, x2 - 0.06], [y, y], color="#F3F6FB", lw=lw + 3.0, zorder=3.4, solid_capstyle="butt")
    for y, x1, x2, net in hsegs:
        ax.plot([x1, x2], [y, y], color=CLASS[net_class(net)], lw=lw, zorder=3.8, solid_capstyle="round")
    for x, y, net in dots:
        dot(ax, x, y, CLASS[net_class(net)], r=0.048, z=4.2)



def fig_display(d):
    W, H = 15.4, 11.3
    fig, ax = canvas(W, H)
    title(ax, H, "屏幕链路 30 Pin 逐脚对应图", stamp(d))
    conns = d["connectors"]
    by_name = {g["name"]: g for g in d["gpio"]}
    P, y0 = 0.3, 9.55
    xa, xb, xc, xd = 3.55, 5.75, 10.75, 12.95    # J3、J1、LCD1、屏幕 的焊盘列

    def yy(n):
        return y0 - (n - 1) * P

    box(ax, xb - 0.35, 0.45, xc - xb + 0.7, 9.5, fc="#F3F6FB", ec="#B9C6DA", lw=1.1)
    box(ax, 0.6, 0.45, xa - 0.6 + 0.32, 9.5, fc=PANEL)
    box(ax, xd - 0.32, 0.45, 2.4, 9.5, fc=PANEL)
    for x, s, sub in ((xa, "主板 J3", None), (xb, "J1", None), (xc, "LCD1", None), (xd, "屏幕尾排", None)):
        txt(ax, x, 10.17, s, size=10, bold=True, ha="center")
    txt(ax, (xb + xc) / 2, 10.17, "TFT050BT231 转接板", size=10, bold=True, ha="center", color="#3B5B8C")
    f1, f2 = d["fpc"]
    txt(ax, (xa + xb) / 2, 0.22, f"{f1['id']} 排线 · {f1['pins']}P {f1['pitch_mm']} mm · 同号直连", size=7.4, ha="center", color=MUTE)
    txt(ax, (xc + xd) / 2, 0.22, f"{f2['id']} 屏幕自带尾排 · 同号直连", size=7.4, ha="center", color=MUTE)

    j3, j1, l1, lcd = (conns[k]["pins"] for k in ("MB.J3", "ADP.J1", "ADP.LCD1", "LCD.FPC"))
    for n in range(1, 31):
        y = yy(n)
        # 左：J3
        cl = CLASS[net_class(j3[n])]
        label = j3[n]
        if label in gp.J3_NET_TO_GPIO:
            g = by_name[gp.J3_NET_TO_GPIO[label]]
            txt(ax, xa - 1.25, y, f"GPIO{g['gpio']}", size=7.2, ha="right", bold=True, color=cl)
        elif label.startswith("VLED"):
            txt(ax, xa - 1.25, y, "SY7200 背光", size=6.6, ha="right", color=MUTE)
        elif label.startswith("DSI_"):
            txt(ax, xa - 1.25, y, "DSI PHY", size=6.6, ha="right", color=MUTE)
        txt(ax, xa - 0.24, y, label, size=7.2, ha="right", color=INK if label != "NC" else MUTE)
        pad(ax, xa, y, n, color=cl if label != "NC" else None, r=0.115)
        pad(ax, xb, y, n, color=cl if label != "NC" else None, r=0.115)
        ax.plot([xa + 0.115, xb - 0.115], [y, y], color=cl, lw=1.3 if label != "NC" else 0.8, zorder=2,
                ls="-" if label != "NC" else (0, (2, 2)))
        # 右：LCD1 → 屏
        net = l1[n]
        cr = CLASS[net_class(net)] if net != "D2_TERM" else CLASS["nc"]
        live = net not in ("NC",)
        pad(ax, xc, y, n, color=cr if live else None, r=0.115)
        pad(ax, xd, y, n, color=cr if live else None, r=0.115)
        ax.plot([xc + 0.115, xd - 0.115], [y, y], color=cr, lw=1.3 if live else 0.8, zorder=2,
                ls="-" if live else (0, (2, 2)))
        txt(ax, xd + 0.24, y, lcd[n], size=7.2, color=INK if live else MUTE)

    # 转接板内部
    xi, xo = xb + 0.115, xc - 0.115
    for n in range(1, 31):
        y = yy(n)
        net = j1[n]
        if net == "GND":
            ax.plot([xi, xi + 0.3], [y, y], color=CLASS["gnd"], lw=1.2, zorder=3)
            ground(ax, xi + 0.3, y, +1)
        elif net == "+3V3":
            ax.plot([xi, xi + 0.3], [y, y], color=CLASS["pwr"], lw=1.2, zorder=3)
            txt(ax, xi + 0.36, y, "3V3", size=5.8, color=CLASS["pwr"], bold=True)
        elif net == "NC":
            txt(ax, xi + 0.14, y, "×", size=7, color=MUTE, ha="center")
        net = l1[n]
        if net == "GND":
            ax.plot([xo - 0.3, xo], [y, y], color=CLASS["gnd"], lw=1.2, zorder=3)
            ground(ax, xo - 0.3, y, -1)
        elif net == "+3V3":
            ax.plot([xo - 0.3, xo], [y, y], color=CLASS["pwr"], lw=1.2, zorder=3)
            txt(ax, xo - 0.36, y, "3V3", size=5.8, color=CLASS["pwr"], bold=True, ha="right")
        elif net == "NC":
            txt(ax, xo - 0.14, y, "×", size=7, color=MUTE, ha="center")
        elif net == "D2_TERM":
            ax.plot([xo - 0.22, xo], [y, y], color=MUTE, lw=1.0, zorder=3)
            ax.add_patch(Rectangle((xo - 0.52, y - 0.05), 0.30, 0.10, fc="white", ec=MUTE, lw=0.9, zorder=4))
            txt(ax, xo - 0.37, y, "10k", size=4.6, color=MUTE, ha="center", z=5)
            ax.plot([xo - 0.68, xo - 0.52], [y, y], color=MUTE, lw=1.0, zorder=3)
            ground(ax, xo - 0.68, y, -1, color=MUTE)
    pairs: dict[str, list[list[int]]] = {}
    for n in range(1, 31):
        for side, pins in ((0, j1), (1, l1)):
            net = pins[n]
            if net in ("GND", "+3V3", "NC", "D2_TERM"):
                continue
            pairs.setdefault(net, [[], []])[side].append(n)
    route_adapter(ax, pairs, yy, P, xi, xo)

    # 图例
    items = [("bl", "背光 约 18 V"), ("pwr", "3.3 V"), ("gnd", "GND"), ("dsi", "MIPI-DSI 2 Lane"),
             ("ctl", "LCD 复位 / TE"), ("tp", "触摸")]
    x = 8.7
    for key, name in items:
        ax.plot([x, x + 0.24], [H - 0.55, H - 0.55], color=CLASS[key], lw=3, solid_capstyle="round")
        txt(ax, x + 0.32, H - 0.55, name, size=7.2)
        x += 0.58 + sum(0.1 if ord(ch) > 255 else 0.056 for ch in name)
    save(fig, "03_display_chain_30pin")


# ───────────────────────── 图 1：整机总图 ─────────────────────────
def fig_system(d):
    W, H = 16.0, 9.6
    fig, ax = canvas(W, H)
    title(ax, H, "整机接线总图", stamp(d))
    groups: dict[str, list[dict]] = {}
    for w in d["wires"]:
        groups.setdefault(w["id"][0], []).append(w)

    def bundle(pts_fn, ws, label, lx, ly):
        k = len(ws)
        for i, w in enumerate(ws):
            off = (i - (k - 1) / 2) * 0.075
            wire(ax, pts_fn(off), net_color(d, w["net"]), lw=1.7, halo=False)
        txt(ax, lx, ly, label, size=7.4, bold=True, ha="center", bg="white", z=8)

    # 主板
    mbx, mby, mbw, mbh = 6.1, 2.5, 3.6, 4.9
    box(ax, mbx, mby, mbw, mbh, fc=PANEL, ec="#AEB6BF", lw=1.2)
    txt(ax, mbx + mbw / 2, mby + mbh - 1.32, "ESP32-P4C5-Module 底板 V1.5", size=9.2, bold=True, ha="center")
    box(ax, mbx + 1.05, mby + 1.55, 1.5, 1.5, fc="white", ec="#AEB6BF")
    txt(ax, mbx + 1.8, mby + 2.52, "核心板", size=8, bold=True, ha="center")
    txt(ax, mbx + 1.8, mby + 2.26, "ESP32-P4", size=7.2, ha="center")
    txt(ax, mbx + 1.8, mby + 2.02, "ESP32-C5", size=7.2, ha="center")
    txt(ax, mbx + 1.8, mby + 1.76, "板内 SDIO", size=6.2, ha="center", color=MUTE)

    def port(x, y, w, h, s, sub=None):
        box(ax, x, y, w, h, fc="white", ec=INK, lw=1.0, r=0.05, z=4)
        txt(ax, x + w / 2, y + h / 2 + (0.09 if sub else 0), s, size=7.2, bold=True, ha="center")
        if sub:
            txt(ax, x + w / 2, y + h / 2 - 0.13, sub, size=5.8, color=MUTE, ha="center")

    port(mbx + 2.25, mby + mbh - 0.95, 1.1, 0.42, "Type-C", "USB TO TTL")
    port(mbx + 0.25, mby + mbh - 0.95, 0.9, 0.42, "TF 卡槽", "背面")
    port(mbx - 0.02, mby + 1.3, 0.6, 2.4, "J4", "2×17")
    port(mbx + 0.9, mby + 0.18, 1.8, 0.48, "J3", "MIPI-DSI 30P")
    port(mbx + mbw - 0.85, mby + 2.09, 0.7, 0.42, "IPEX", "C5")

    # 电源 / 天线 / SD
    other = {o["id"]: o for o in d["other"]}
    box(ax, mbx + 2.0, 8.05, 1.6, 0.55, fc="white", ec=INK)
    txt(ax, mbx + 2.8, 8.33, "5 V / 3 A USB-C 电源", size=7.4, bold=True, ha="center")
    wire(ax, [(mbx + 2.8, 8.05), (mbx + 2.8, mby + mbh - 0.53)], net_color(d, "P5V"), lw=2.4, halo=False)
    tag(ax, mbx + 2.8, 7.72, "G1", net_color(d, "P5V"))
    box(ax, mbx + 0.0, 8.05, 1.4, 0.55, fc="white", ec=INK)
    txt(ax, mbx + 0.7, 8.33, "microSD 卡", size=7.4, bold=True, ha="center")
    wire(ax, [(mbx + 0.7, 8.05), (mbx + 0.7, mby + mbh - 0.53)], MUTE, lw=1.6, halo=False, ls=(0, (3, 2)))
    tag(ax, mbx + 0.7, 7.72, "G3", MUTE)
    box(ax, 10.6, 7.35, 1.5, 0.55, fc="white", ec=INK)
    txt(ax, 11.35, 7.63, "C5 双频天线", size=7.4, bold=True, ha="center")
    wire(ax, [(mbx + mbw - 0.15, mby + 2.3), (10.2, mby + 2.3), (10.2, 7.62), (10.6, 7.62)], "#546E7A", lw=1.6, halo=False)
    tag(ax, 10.2, 6.6, "G2", "#546E7A")

    # 屏幕链路
    ax_, ay_ = 10.9, 2.12
    box(ax, ax_, ay_, 1.7, 2.1, fc="#F3F6FB", ec="#B9C6DA", lw=1.1)
    txt(ax, ax_ + 0.85, ay_ + 1.82, "转接板", size=8.6, bold=True, ha="center", color="#3B5B8C")
    txt(ax, ax_ + 0.85, ay_ + 1.58, "TFT050BT231", size=6.2, color=MUTE, ha="center")
    port(ax_ - 0.02, ay_ + 0.3, 0.6, 1.0, "J1")
    port(ax_ + 1.12, ay_ + 0.3, 0.6, 1.0, "LCD1")
    lx_, ly_ = 13.45, 1.2
    box(ax, lx_, ly_, 2.0, 5.6, fc="#101418", ec="#101418", r=0.14)
    box(ax, lx_ + 0.12, ly_ + 0.45, 1.76, 4.9, fc="#1D2733", ec="#1D2733", r=0.06, z=2)
    txt(ax, lx_ + 1.0, ly_ + 3.2, "5 英寸", size=10, bold=True, color="white", ha="center")
    txt(ax, lx_ + 1.0, ly_ + 2.88, "720 × 1280", size=8, color="#C9D1D9", ha="center")
    txt(ax, lx_ + 1.0, ly_ + 2.6, "JD9365 · CHSC5432", size=6.6, color="#8B949E", ha="center")
    txt(ax, lx_ + 1.0, ly_ - 0.22, "YDP500BT004-V1", size=7, color=MUTE, ha="center")
    ribbon = dict(color="#C9A227", lw=7.5, solid_capstyle="butt", zorder=3)
    yj3 = mby + 0.42
    ax.plot([mbx + 2.7, 9.9, 9.9, ax_], [yj3, yj3, ay_ + 0.8, ay_ + 0.8], **ribbon, solid_joinstyle="round")
    tag(ax, 9.9, (yj3 + ay_ + 0.8) / 2 - 0.02, "F1", "#8D6E00")
    ax.plot([ax_ + 1.7, lx_], [ay_ + 0.8, ay_ + 0.8], **ribbon)
    tag(ax, (ax_ + 1.7 + lx_) / 2, ay_ + 0.8, "F2", "#8D6E00")

    # 分线板与传感器
    bx_, by_, bw_, bh_ = 3.55, 2.2, 1.05, 5.3
    box(ax, bx_, by_, bw_, bh_, fc="#FFFDF5", ec="#D9C98A", lw=1.1)
    txt(ax, bx_ + bw_ / 2, by_ + bh_ + 0.2, "分线板", size=8.6, bold=True, ha="center")
    for i, net in enumerate(("P5V", "GND", "P3V3", "SDA", "SCL")):
        xx = bx_ + 0.2 + i * (bw_ - 0.4) / 4
        ax.plot([xx, xx], [by_ + 0.25, by_ + bh_ - 0.25], color=net_color(d, net), lw=2.0, zorder=2, solid_capstyle="round", alpha=0.85)
    yj4 = mby + 2.5
    bundle(lambda o: [(mbx, yj4 + o), (bx_ + bw_, yj4 + o)], groups["A"], "A1–A6", (mbx + bx_ + bw_) / 2, yj4 + 0.42)
    dev = {x["name"]: x for x in d["i2c"]["sensor"]["devices"]}
    mods = [("B", "SPS30", "颗粒物", 6.55), ("C", "SCD41", "CO₂", 5.15), ("D", "SHT40", "温湿度", 3.95), ("E", "SGP41", "VOC / NOx", 2.75)]
    for g, name, sub, y in mods:
        box(ax, 0.6, y - 0.48, 1.75, 0.96, fc=PANEL)
        txt(ax, 0.78, y + 0.2, name, size=9.6, bold=True)
        txt(ax, 0.78, y - 0.05, sub, size=6.6, color=MUTE)
        rail = dev[name]["rail"]
        txt(ax, 0.78, y - 0.28, f"0x{dev[name]['addr']:02X}", size=6.8)
        txt(ax, 1.22, y - 0.28, f"{d['rails'][rail]['volts']:g} V", size=6.8, bold=True, color=net_color(d, rail))
        ws = groups[g]
        bundle(lambda o, y=y: [(2.35, y + o), (bx_, y + o)], ws, f"{g}1–{g}{len(ws)}", (2.35 + bx_) / 2, y + (0.36 if len(ws) > 4 else 0.32))
    by_name = {g["name"]: g for g in d["gpio"]}
    s = d["i2c"]["sensor"]
    txt(ax, 0.6, 1.55, f"传感器 I²C　SDA GPIO{by_name[s['sda']]['gpio']} · SCL GPIO{by_name[s['scl']]['gpio']} · {s['freq_hz'] // 1000} kHz", size=7.4)
    b = d["i2c"]["board"]
    txt(ax, 0.6, 1.25, f"触摸 I²C　SDA GPIO{by_name[b['sda']]['gpio']} · SCL GPIO{by_name[b['scl']]['gpio']}　背光 GPIO{by_name['LCD_BL_PWM']['gpio']}　LCD 复位 GPIO{by_name['LCD_RST']['gpio']}", size=7.4)
    txt(ax, 0.6, 0.86, "逐线接法见 02 传感器线束图、03 屏幕链路图", size=7, color=MUTE)
    save(fig, "01_system_overview")


def main() -> int:
    d = gp.load()
    errors = gp.validate(d)
    if errors:
        print("pinmap.yaml 校验失败，未绘图：")
        for e in errors:
            print("  -", e)
        return 1
    setup_fonts()
    fig_system(d)
    fig_sensor(d)
    fig_display(d)
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
