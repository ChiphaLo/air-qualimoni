#!/usr/bin/env python3
"""校验 hardware/pinmap.yaml 并生成 generated/ 下的全部派生文件。

    python tools/gen_pinmap.py            校验 + 生成
    python tools/gen_pinmap.py --check    只校验

依赖：PyYAML（ESP-IDF 的 Python 环境自带）。
"""
from __future__ import annotations

import csv
import io
import json
import sys
from pathlib import Path

import yaml

HW = Path(__file__).resolve().parent.parent
SRC = HW / "pinmap.yaml"
OUT = HW / "generated"

# J3 上的信号网络 → gpio 表里的名字
J3_NET_TO_GPIO = {
    "LCD_RST": "LCD_RST", "LCD_TE": "LCD_TE", "TP_INT": "TOUCH_INT",
    "TP_SDA": "TOUCH_I2C_SDA", "TP_SCL": "TOUCH_I2C_SCL", "TP_RST": "TOUCH_RST",
}
# 转接板 LCD1 网络 → 屏幕规格书针名
LCD_EXPECT = {
    "GND": {"GND", "TP-GND"}, "+3V3": {"CTP_VDD", "VCC18", "VCC28"},
    "TP_SCL": {"CTP_SCL"}, "TP_SDA": {"CTP_SDA"}, "TP_INT": {"CTP_INT"}, "TP_RST": {"CTP_RST"},
    "VLED+": {"LEDA"}, "VLED-": {"LEDK"}, "LCD_TE": {"TE"}, "LCD_RST": {"RESET"}, "NC": {"ID"},
    "D2_TERM": {"D2N", "D2P"},
    "DSI_D1_N": {"D1N"}, "DSI_D1_P": {"D1P"}, "DSI_D0_N": {"D0N"}, "DSI_D0_P": {"D0P"},
    "DSI_CLK_N": {"CLKN"}, "DSI_CLK_P": {"CLKP"},
}
NET_SOURCE = {
    "VLED+": "SY7200 升压恒流输出（约 18 V）", "VLED-": "SY7200 恒流回路（40 mA，不可接地）",
    "+3V3": "主板 +3V3", "GND": "GND", "NC": "悬空", "D2_TERM": "转接板 10 kΩ 下拉到 GND",
}
POWER_PIN_NAMES = {"VDD", "VCC", "VIN"}


def load() -> dict:
    with io.open(SRC, encoding="utf-8") as f:
        return yaml.safe_load(f)


def split_ref(ref: str) -> tuple[str, int]:
    conn, pin = ref.rsplit(".", 1)
    return conn, int(pin)


def net_volts(d: dict, net: str) -> float | None:
    return d["rails"][net]["volts"] if net in d["rails"] else None


def net_label(d: dict, net: str) -> str:
    return d["rails"][net]["net"] if net in d["rails"] else net


def wire_color(d: dict, net: str) -> str:
    return (d["rails"].get(net) or d["signals"][net])["wire"]


def validate(d: dict) -> list[str]:
    err: list[str] = []
    gp = d["gpio"]
    by_name = {g["name"]: g for g in gp}
    if len(by_name) != len(gp):
        err.append("gpio: 名字重复")
    seen: dict[int, str] = {}
    for g in gp:
        if not 0 <= g["gpio"] <= 54:
            err.append(f"gpio {g['name']}: GPIO{g['gpio']} 超出 0–54")
        if g["gpio"] in seen:
            err.append(f"GPIO{g['gpio']} 被 {seen[g['gpio']]} 和 {g['name']} 同时占用")
        seen[g["gpio"]] = g["name"]

    for bus_name, bus in d["i2c"].items():
        for k in ("sda", "scl"):
            if bus[k] not in by_name:
                err.append(f"i2c.{bus_name}.{k}: 未知引脚 {bus[k]}")
        addrs: dict[int, str] = {}
        for dev in bus["devices"]:
            if dev["addr"] in addrs:
                err.append(f"i2c.{bus_name}: 地址 0x{dev['addr']:02X} 冲突（{addrs[dev['addr']]} / {dev['name']}）")
            addrs[dev["addr"]] = dev["name"]
            v = d["rails"][dev["rail"]]["volts"]
            if "vmin" in dev and not dev["vmin"] <= v <= dev["vmax"]:
                err.append(f"{dev['name']}: 供电 {v} V 不在 {dev['vmin']}–{dev['vmax']} V 内")

    conns = d["connectors"]
    sens = d["i2c"]["sensor"]
    sda_gpio = by_name[sens["sda"]]["gpio"]
    scl_gpio = by_name[sens["scl"]]["gpio"]
    dev_rail = {dev["name"]: dev["rail"] for dev in sens["devices"]}
    used: dict[str, str] = {}

    def check_end(w: dict, ref: str) -> None:
        conn, pin = split_ref(ref)
        if conn not in conns or pin not in conns[conn]["pins"]:
            err.append(f"线 {w['id']}: 端点 {ref} 不存在")
            return
        if ref in used:
            err.append(f"线 {w['id']}: 端点 {ref} 已被 {used[ref]} 占用")
        used[ref] = w["id"]
        label, net = conns[conn]["pins"][pin], w["net"]
        if conn == "MB.J4":
            want = {"P5V": "VIN_5V", "P3V3": "+3V3", "GND": "GND",
                    "SDA": f"GPIO{sda_gpio}", "SCL": f"GPIO{scl_gpio}"}[net]
            if label != want:
                err.append(f"线 {w['id']}: {ref} 是 {label}，与网络 {net}（应为 {want}）不符")
        elif conn.startswith("BRK."):
            if label != net:
                err.append(f"线 {w['id']}: {ref} 是 {label}，与网络 {net} 不符")
        else:
            module = conn.split(".")[0]
            if label in POWER_PIN_NAMES:
                if net != dev_rail[module]:
                    err.append(f"线 {w['id']}: {module} 电源脚接到 {net}，应为 {dev_rail[module]}")
            elif label == "SEL":
                if net != "GND":
                    err.append(f"线 {w['id']}: SPS30 SEL 必须接 GND")
            elif label != net:
                err.append(f"线 {w['id']}: {ref} 是 {label}，与网络 {net} 不符")

    ids = set()
    for w in d["wires"]:
        if w["id"] in ids:
            err.append(f"线号 {w['id']} 重复")
        ids.add(w["id"])
        check_end(w, w["from"])
        check_end(w, w["to"])

    for conn, c in conns.items():
        if conn.startswith(("MB.", "ADP.", "LCD.")):
            continue
        for pin in c["pins"]:
            if f"{conn}.{pin}" not in used:
                err.append(f"{conn}.{pin}（{c['pins'][pin]}）没有接线")

    for f in d["fpc"]:
        a, b = conns[f["a"]]["pins"], conns[f["b"]]["pins"]
        if len(a) != f["pins"] or len(b) != f["pins"]:
            err.append(f"{f['id']}: 针数不是 {f['pins']}")
        for n in range(1, f["pins"] + 1):
            if f["b"] == "LCD.FPC":
                if b[n] not in LCD_EXPECT.get(a[n], set()):
                    err.append(f"{f['id']}: 第 {n} 脚 转接板 {a[n]} ↔ 屏幕 {b[n]} 不匹配")
            elif a[n] != b[n]:
                err.append(f"{f['id']}: 第 {n} 脚 {a[n]} ↔ {b[n]} 不一致")

    j1, lcd1 = set(conns["ADP.J1"]["pins"].values()), set(conns["ADP.LCD1"]["pins"].values())
    for net in (j1 ^ lcd1) - {"D2_TERM"}:
        err.append(f"转接板: 网络 {net} 只出现在一侧")
    for net, name in J3_NET_TO_GPIO.items():
        if name not in by_name:
            err.append(f"J3 网络 {net} 在 gpio 表中找不到 {name}")
    mount = d["display"].get("mount", {})
    if mount.get("rotate_ccw") not in (0, 90, 180, 270):
        err.append("display.mount.rotate_ccw 只能是 0 / 90 / 180 / 270")
    elif (mount["rotate_ccw"] in (90, 270)) != (mount.get("orientation") == "landscape"):
        err.append("display.mount: orientation 与 rotate_ccw 不一致（横屏须转 90 或 270）")
    return err


# ───────────────────────── 派生数据 ─────────────────────────
def display_chain(d: dict) -> list[dict]:
    conns = d["connectors"]
    by_name = {g["name"]: g for g in d["gpio"]}
    j1 = conns["ADP.J1"]["pins"]
    rows = []
    for m in range(1, 31):
        net = conns["ADP.LCD1"]["pins"][m]
        j_pins = [n for n, v in j1.items() if v == net] if net not in ("NC", "D2_TERM") else []
        if net in J3_NET_TO_GPIO:
            src = f"GPIO{by_name[J3_NET_TO_GPIO[net]]['gpio']}"
        elif net.startswith("DSI_"):
            src = "P4 MIPI-DSI PHY 专用脚"
        else:
            src = NET_SOURCE[net]
        rows.append({"lcd_pin": m, "lcd_name": conns["LCD.FPC"]["pins"][m], "net": net,
                     "j_pins": j_pins, "source": src})
    return rows


def wire_rows(d: dict) -> list[dict]:
    conns = d["connectors"]
    rows = []
    for w in d["wires"]:
        fc, fp = split_ref(w["from"])
        tc, tp = split_ref(w["to"])
        v = net_volts(d, w["net"])
        rows.append({
            "id": w["id"], "from_conn": fc, "from_pin": fp, "from_label": net_label(d, conns[fc]["pins"][fp]),
            "to_conn": tc, "to_pin": tp, "to_label": net_label(d, conns[tc]["pins"][tp]),
            "net": net_label(d, w["net"]),
            "volts": "" if v is None else f"{v:g}",
            "color": wire_color(d, w["net"]) if w["kind"] == "dupont" else "按实物",
            "kind": {"dupont": "杜邦母-母", "zhr5": "ZHR-5 成品线"}[w["kind"]],
            "note": w.get("note", ""),
        })
    return rows


def breakout_nets(d: dict) -> dict[str, list[str]]:
    nets: dict[str, list[str]] = {}
    for conn, c in d["connectors"].items():
        if conn.startswith("BRK."):
            for pin, net in c["pins"].items():
                nets.setdefault(net, []).append(f"{conn[4:]}-{pin}")
    return nets


# ───────────────────────── 输出：C 头文件 ─────────────────────────
def gen_header(d: dict) -> str:
    m = d["meta"]
    L = [
        "/* 自动生成，请勿手改。",
        f" * 来源: hardware/pinmap.yaml  hw_rev={m['hw_rev']}  updated={m['updated']}",
        " * 重新生成: python hardware/tools/gen_pinmap.py",
        " * 本文件不依赖 ESP-IDF 头文件，固件与 PC 端模拟界面共用。 */",
        "#pragma once",
        "",
        f"#define BOARD_HW_REV \"{m['hw_rev']}\"",
        "",
        "/* ---- GPIO（-1 = 固件不配置；BOARD_NET_* 记录该信号实际所在的 GPIO）---- */",
    ]
    for g in d["gpio"]:
        cmt = g["route"] + ("；" + g["note"] if g.get("note") else "")
        if g["fw"]:
            L.append(f"#define BOARD_PIN_{g['name']:<16} ({g['gpio']})   /* {cmt} */")
        else:
            L.append(f"#define BOARD_PIN_{g['name']:<16} (-1)   /* {cmt} */")
            L.append(f"#define BOARD_NET_{g['name']:<16} ({g['gpio']})")
    for bus_name, bus in d["i2c"].items():
        U = bus_name.upper()
        L += ["", f"/* ---- I2C: {bus_name} ---- */",
              f"#define BOARD_I2C_{U}_PORT            ({bus['port']})",
              f"#define BOARD_I2C_{U}_SDA             BOARD_PIN_{bus['sda']}",
              f"#define BOARD_I2C_{U}_SCL             BOARD_PIN_{bus['scl']}",
              f"#define BOARD_I2C_{U}_FREQ_HZ         ({bus['freq_hz']})",
              f"#define BOARD_I2C_{U}_INTERNAL_PULLUP ({int(bus['internal_pullup'])})"]
        for dev in bus["devices"]:
            L.append(f"#define BOARD_I2C_ADDR_{dev['name']:<12} (0x{dev['addr']:02X})")
    ds, t, bl = d["display"], d["display"]["timing"], d["display"]["backlight"]
    L += ["", "/* ---- 屏幕 ---- */",
          f"#define BOARD_LCD_H_RES             ({ds['h_res']})",
          f"#define BOARD_LCD_V_RES             ({ds['v_res']})",
          f"#define BOARD_LCD_BITS_PER_PIXEL    ({16 if ds['color'] == 'RGB565' else 24})",
          f"#define BOARD_DSI_LANES             ({ds['dsi']['lanes']})",
          f"#define BOARD_DSI_LANE_MBPS         ({ds['dsi']['lane_mbps']})",
          f"#define BOARD_DSI_DPI_CLK_MHZ       ({ds['dsi']['dpi_clk_mhz']})",
          f"#define BOARD_DSI_PHY_LDO_CHAN      ({ds['dsi']['phy_ldo_chan']})",
          f"#define BOARD_DSI_PHY_LDO_MV        ({ds['dsi']['phy_ldo_mv']})"]
    for k in ("hbp", "hsync", "hfp", "vbp", "vsync", "vfp"):
        L.append(f"#define BOARD_LCD_{k.upper():<18} ({t[k]})")
    L += [f"#define BOARD_LCD_BL_PWM_HZ         ({bl['pwm_hz']})",
          f"#define BOARD_LCD_BL_ACTIVE_HIGH    ({int(bl['active_high'])})",
          "/* 界面方向：逻辑分辨率与相对面板的逆时针转角（PPA 旋转后写入面板帧缓冲） */",
          f"#define BOARD_LCD_ROTATE_CCW        ({ds['mount']['rotate_ccw']})",
          f"#define BOARD_UI_H_RES              ({ds['v_res'] if ds['mount']['rotate_ccw'] in (90, 270) else ds['h_res']})",
          f"#define BOARD_UI_V_RES              ({ds['h_res'] if ds['mount']['rotate_ccw'] in (90, 270) else ds['v_res']})",
          "", "/* ---- 触摸 ---- */"]
    for k in ("x_max", "y_max", "swap_xy", "mirror_x", "mirror_y"):
        L.append(f"#define BOARD_TOUCH_{k.upper():<16} ({int(d['touch'][k])})")
    sd = d["storage"]["sdmmc"]
    L += ["", "/* ---- microSD ---- */",
          f"#define BOARD_SDMMC_SLOT            ({sd['slot']})",
          f"#define BOARD_SDMMC_WIDTH           ({sd['width']})", ""]
    return "\n".join(L)


# ───────────────────────── 输出：接线表 Markdown ─────────────────────────
def gen_markdown(d: dict) -> str:
    m = d["meta"]
    conns = d["connectors"]
    L = ["# 接线表", "",
         f"硬件版本 {m['hw_rev']}，{m['updated']}。由 `pinmap.yaml` 生成。未经实物验证。", "",
         f"- 主板：{m['mainboard']}", f"- 屏幕：{m['display']}", f"- 转接板：{m['adapter']}", "",
         f"## 1 传感器线束（{len(d['wires'])} 根）", "",
         "| 线号 | 起点 | 终点 | 网络 | 电压 | 线色 | 线型 | 备注 |", "|-|-|-|-|-|-|-|-|"]
    for r in wire_rows(d):
        v = f"{r['volts']} V" if r["volts"] else "3.3 V 逻辑"
        L.append(f"| {r['id']} | {r['from_conn']}-{r['from_pin']}（{r['from_label']}） | "
                 f"{r['to_conn']}-{r['to_pin']}（{r['to_label']}） | {r['net']} | {v} | {r['color']} | {r['kind']} | {r['note']} |")
    L += ["", "MB = 主板，BRK = 分线板。J4 以方形焊盘为 1 脚，并以板上丝印（5V / GND / 3V3 / IO1 / IO2）复核。", "",
          "## 2 分线板内部连通", "", "| 网络 | 焊在一起的针 |", "|-|-|"]
    for net, pins in breakout_nets(d).items():
        L.append(f"| {net_label(d, net)} | {'、'.join(pins)} |")
    L += ["", "| 位号 | 规格 | 跨接 | 默认 | 说明 |", "|-|-|-|-|-|"]
    for p in d["breakout_parts"]:
        a, b = (net_label(d, x) for x in p["between"])
        L.append(f"| {p['ref']} | {p['value']} | {a} ↔ {b} | {'焊' if p['fit'] else '不焊'} | {p['note']} |")
    L += ["", "各排针针序："]
    for conn, c in conns.items():
        if conn.startswith("BRK."):
            seq = " / ".join(f"{n}-{net_label(d, v)}" for n, v in c["pins"].items())
            L.append(f"- {c['title']}：{seq}")
    L += ["", "## 3 屏幕链路（逐脚）", "",
          "主板 J3 —F1 排线（同号直连）→ 转接板 J1 → 转接板 LCD1 —F2（屏幕尾排）→ 屏幕。", "",
          "| 屏幕脚 | 屏幕针名 | 网络 | 转接板 J1 / 主板 J3 脚 | 主板侧来源 |", "|-|-|-|-|-|"]
    for r in display_chain(d):
        j = "、".join(str(x) for x in r["j_pins"]) or "—"
        L.append(f"| {r['lcd_pin']} | {r['lcd_name']} | {r['net']} | {j} | {r['source']} |")
    L += ["", "J3 / J1 的 8、19、20、22、23 脚悬空。转接板被动件："]
    L += [f"- {x}" for x in d["adapter_parts"]]
    L += ["", "| 排线 | 两端 | 规格 | 说明 |", "|-|-|-|-|"]
    for f in d["fpc"]:
        L.append(f"| {f['id']} | {f['a']} ↔ {f['b']} | {f['pins']}P {f['pitch_mm']} mm | {f['note']} |")
    L += ["", "## 4 其余连接", "", "| 编号 | 从 | 到 | 说明 |", "|-|-|-|-|"]
    for o in d["other"]:
        L.append(f"| {o['id']} | {o['from']} | {o['to']} | {o['note']} |")
    L += ["", "## 5 GPIO 分配", "", "| 信号 | GPIO | 固件使用 | 走线 | 说明 |", "|-|-|-|-|-|"]
    for g in sorted(d["gpio"], key=lambda x: (x["scope"] != "project", x["gpio"])):
        use = "是" if g["fw"] else ("保留" if g["scope"] == "onboard" else "不驱动")
        L.append(f"| {g['name']} | {g['gpio']} | {use} | {g['route']} | {g.get('note', '')} |")
    alt = d["alternates"]["sensor_i2c"]
    L += ["", f"传感器 I²C 备选：SDA GPIO{alt['sda_gpio']}（{alt['sda_pin']}）、SCL GPIO{alt['scl_gpio']}（{alt['scl_pin']}）。", "",
          "## 6 I²C 器件", "", "| 总线 | 端口 | SDA / SCL | 速率 | 器件 | 地址 | 供电 | 说明 |", "|-|-|-|-|-|-|-|-|"]
    by_name = {g["name"]: g for g in d["gpio"]}
    for bus_name, bus in d["i2c"].items():
        for dev in bus["devices"]:
            L.append(f"| {bus_name} | {bus['port']} | GPIO{by_name[bus['sda']]['gpio']} / GPIO{by_name[bus['scl']]['gpio']} | "
                     f"{bus['freq_hz'] // 1000} kHz | {dev['name']} | 0x{dev['addr']:02X} | {net_label(d, dev['rail'])} | {dev.get('note', '')} |")
    L += [""] + [f"- {n} 总线上拉：{b['pullup']}" for n, b in d["i2c"].items()]
    L += ["", "## 7 到货后核实", ""] + [f"{i}. {x}" for i, x in enumerate(d["verify"], 1)] + [""]
    return "\n".join(L)


def gen_csv(d: dict) -> str:
    buf = io.StringIO()
    rows = wire_rows(d)
    w = csv.DictWriter(buf, fieldnames=list(rows[0].keys()), lineterminator="\n")
    w.writeheader()
    w.writerows(rows)
    return buf.getvalue()


def gen_json(d: dict) -> str:
    keep = ("schema", "meta", "rails", "gpio", "alternates", "i2c", "display", "touch", "storage",
            "connectors", "wires", "fpc")
    out = {k: d[k] for k in keep}
    out["display_chain"] = display_chain(d)
    return json.dumps(out, ensure_ascii=False, indent=2) + "\n"


def gen_sdkconfig(d: dict) -> str:
    """ESP-Hosted（P4 ↔ C5 的 SDIO）引脚不走 board_pins.h，而是 Kconfig 选项；这里生成对应的 sdkconfig 片段，
    由 firmware/CMakeLists.txt 追加到 SDKCONFIG_DEFAULTS。"""
    g = {x["name"]: x["gpio"] for x in d["gpio"]}
    L = ["# 自动生成，请勿手改。来源: hardware/pinmap.yaml；重新生成: python hardware/tools/gen_pinmap.py",
         "CONFIG_ESP_HOSTED_P4_DEV_BOARD_NONE=y",
         "CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE=y",
         "CONFIG_ESP_HOSTED_SDIO_SLOT_1=y",
         "CONFIG_ESP_HOSTED_SDIO_4_BIT_BUS=y",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CLK_SLOT_1={g['C5_SDIO_CLK']}",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_CMD_SLOT_1={g['C5_SDIO_CMD']}",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D0_SLOT_1={g['C5_SDIO_D0']}",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D1_4BIT_BUS_SLOT_1={g['C5_SDIO_D1']}",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D2_4BIT_BUS_SLOT_1={g['C5_SDIO_D2']}",
         f"CONFIG_ESP_HOSTED_PRIV_SDIO_PIN_D3_4BIT_BUS_SLOT_1={g['C5_SDIO_D3']}",
         f"CONFIG_ESP_HOSTED_SDIO_GPIO_RESET_SLAVE={g['C5_RESET']}",
         # C5 的 CHIP_PU 低电平复位：平时为高，拉低再放开
         "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y"]
    return "\n".join(L) + "\n"


def main() -> int:
    d = load()
    errors = validate(d)
    if errors:
        print("pinmap.yaml 校验失败：")
        for e in errors:
            print("  -", e)
        return 1
    print(f"校验通过：{len(d['gpio'])} 个 GPIO，{len(d['wires'])} 根线，"
          f"{sum(len(b['devices']) for b in d['i2c'].values())} 个 I2C 器件")
    if "--check" in sys.argv:
        return 0
    OUT.mkdir(exist_ok=True)
    files = {
        "board_pins.h": (gen_header(d), "utf-8"),
        "wiring_table.md": (gen_markdown(d), "utf-8"),
        "wiring_table.csv": (gen_csv(d), "utf-8-sig"),
        "pinmap.json": (gen_json(d), "utf-8"),
        "sdkconfig.pins": (gen_sdkconfig(d), "utf-8"),
    }
    for name, (text, enc) in files.items():
        (OUT / name).write_text(text, encoding=enc, newline="\n")
        print("  写入", OUT / name)
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
