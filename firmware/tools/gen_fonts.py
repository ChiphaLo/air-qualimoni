#!/usr/bin/env python3
"""生成界面用的 LVGL 位图字体（components/am_ui/src/fonts/*.c）。

只收录界面里实际出现的汉字：扫描 am_ui 与 am_core 源码中的字符串字面量得到字符表，
所以改了界面文字之后要重新运行一次本脚本。另外生成一套 GB2312 一级汉字（3755 字）作为
28 px 字体的后备，用来显示中文 Wi-Fi 名称。

依赖：Node.js（脚本会把 lv_font_conv 装到 --tool-dir），以及
  - 思源黑体 / Noto Sans SC 的 Medium 与 Bold 字重（SIL OFL 1.1）
  - LVGL 仓库 scripts/built_in_font 里的 FontAwesome5-Solid+Brands+Regular.woff（图标）
    和 Montserrat-Medium.ttf（下标 ₂，SIL OFL 1.1）

用法：
  python tools/gen_fonts.py --lvgl <lvgl 源码目录> [--medium x.otf] [--bold y.otf]
"""
from __future__ import annotations

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

FW = Path(__file__).resolve().parent.parent
OUT = FW / "components" / "am_ui" / "src" / "fonts"
SCAN = [FW / "components" / "am_ui" / "src", FW / "components" / "am_core" / "src"]
CONV_VERSION = "1.5.3"

# 与 LVGL 内置字体相同的一组图标（LV_SYMBOL_*），外加界面自己用到的三个
LV_SYMBOLS = [
    61441, 61448, 61451, 61452, 61453, 61457, 61459, 61461, 61465, 61468, 61473, 61478, 61479, 61480, 61502,
    61507, 61512, 61515, 61516, 61517, 61521, 61522, 61523, 61524, 61543, 61544, 61550, 61552, 61553, 61556,
    61559, 61560, 61561, 61563, 61587, 61589, 61636, 61637, 61639, 61641, 61664, 61671, 61674, 61683, 61724,
    61732, 61787, 61931, 62016, 62017, 62018, 62019, 62020, 62087, 62099, 62212, 62189, 62810, 63426, 63650,
]
EXTRA_SYMBOLS = [0xF201, 0xF2DB, 0xF023]  # chart-line、microchip、lock

ASCII = list(range(0x20, 0x7F))
ALWAYS = "°µ³₂·…—、，。：（）"  # 单位和常用标点
LATIN_EXTRA = "₂"  # 思源黑体 / Noto Sans SC 里没有的字符，改从 LVGL 自带的 Montserrat 取


def used_chars() -> list[int]:
    """源码字符串字面量里出现的非 ASCII 字符。"""
    lit = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
    found: set[str] = set(ALWAYS)
    for d in SCAN:
        for f in sorted(d.glob("*.c")) + sorted(d.glob("*.h")):
            text = f.read_text(encoding="utf-8")
            text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)  # 注释里的汉字不算
            text = re.sub(r"//[^\n]*", "", text)
            for m in lit.finditer(text):
                found.update(ch for ch in m.group(1) if ord(ch) > 0x7F)
    return sorted(ord(c) for c in found)


def gb2312_level1() -> list[int]:
    cps = set()
    for b1 in range(0xB0, 0xD8):
        for b2 in range(0xA1, 0xFF):
            try:
                cps.add(ord(bytes([b1, b2]).decode("gb2312")))
            except UnicodeDecodeError:
                pass
    cps.update(ord(c) for c in "、。·—…‘’“”〈〉《》「」『』【】！（），：；？～￥")
    return sorted(cps)


def ranges(cps: list[int]) -> list[str]:
    """把码点压成 lv_font_conv 的 -r 参数，分成若干段避免单个参数过长。"""
    cps = sorted(set(cps))
    parts: list[str] = []
    i = 0
    while i < len(cps):
        j = i
        while j + 1 < len(cps) and cps[j + 1] == cps[j] + 1:
            j += 1
        parts.append(f"0x{cps[i]:X}" if i == j else f"0x{cps[i]:X}-0x{cps[j]:X}")
        i = j + 1
    out, cur = [], ""
    for p in parts:
        if len(cur) + len(p) + 1 > 1500:
            out.append(cur)
            cur = ""
        cur = p if not cur else cur + "," + p
    if cur:
        out.append(cur)
    return out


def check_coverage(font: Path, cps: list[int], what: str) -> None:
    try:
        from fontTools.ttLib import TTFont
    except ImportError:
        print(f"  （未安装 fontTools，跳过 {what} 的缺字检查）")
        return
    cmap = TTFont(str(font), fontNumber=0, lazy=True).getBestCmap()
    missing = [cp for cp in cps if cp not in cmap]
    if missing:
        sys.exit(f"{font.name} 缺少 {what} 需要的字符: " + " ".join(f"U+{c:04X}({chr(c)})" for c in missing[:40]))


def ensure_tool(tool_dir: Path) -> Path:
    js = tool_dir / "node_modules" / "lv_font_conv" / "lv_font_conv.js"
    if not js.exists():
        npm = shutil.which("npm")
        if not npm:
            sys.exit("找不到 npm，请先安装 Node.js")
        tool_dir.mkdir(parents=True, exist_ok=True)
        subprocess.run([npm, "install", "--no-audit", "--no-fund", "--prefix", str(tool_dir),
                        f"lv_font_conv@{CONV_VERSION}"], check=True)
    return js


def convert(js: Path, name: str, size: int, bpp: int, sources: list[tuple[Path, list[int]]],
            fallback: str | None = None, kerning: bool = True) -> None:
    node = shutil.which("node")
    if not node:
        sys.exit("找不到 node，请先安装 Node.js")
    out = OUT / f"{name}.c"
    cmd = [node, str(js), "--size", str(size), "--bpp", str(bpp), "--format", "lvgl", "--no-compress",
           "--lv-include", "lvgl.h", "--lv-font-name", name, "-o", str(out)]
    if not kerning:
        cmd.append("--no-kerning")
    if fallback:
        cmd += ["--lv-fallback", fallback]
    n = 0
    for font, cps in sources:
        cmd += ["--font", str(font)]
        for r in ranges(cps):
            cmd += ["-r", r]
        n += len(set(cps))
    subprocess.run(cmd, check=True)
    # 文件头里会带上完整命令行（含本机路径），换成一句固定说明
    src = out.read_text(encoding="utf-8")
    src = re.sub(r"^ \* Opts: .*$", " * Opts: 由 tools/gen_fonts.py 生成，请勿手改", src, count=1, flags=re.M)
    out.write_text(src, encoding="utf-8", newline="\n")
    print(f"  {out.name:22s} {size:3d} px  {bpp} bpp  {n:5d} 字  {out.stat().st_size / 1024:7.0f} KB (源码)")


def first_existing(cands: list[Path]) -> Path | None:
    return next((p for p in cands if p.exists()), None)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--lvgl", type=Path, default=FW / "sim" / "lvgl", help="LVGL 源码目录（取 FontAwesome 字体）")
    ap.add_argument("--medium", type=Path, help="正文字体（Medium 字重）")
    ap.add_argument("--bold", type=Path, help="数字与标题字体（Bold 字重）")
    ap.add_argument("--tool-dir", type=Path, default=FW / "tools" / ".fonttool", help="lv_font_conv 的安装位置")
    args = ap.parse_args()

    builtin = args.lvgl / "scripts" / "built_in_font"
    win = Path("C:/Windows/Fonts")
    medium = args.medium or first_existing([
        win / "Noto Sans SC Medium (TrueType).otf", Path("/usr/share/fonts/opentype/noto/NotoSansCJK-Medium.ttc"),
        builtin / "SourceHanSansSC-Normal.otf"])
    bold = args.bold or first_existing([
        win / "Noto Sans SC Bold (TrueType).otf", Path("/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc"),
        builtin / "SourceHanSansSC-Normal.otf"])
    fa = builtin / "FontAwesome5-Solid+Brands+Regular.woff"
    latin = builtin / "Montserrat-Medium.ttf"
    for p, what in ((medium, "--medium"), (bold, "--bold"), (fa, "--lvgl"), (latin, "--lvgl")):
        if p is None or not p.exists():
            sys.exit(f"找不到字体文件，请用 {what} 指定")

    extra = [ord(c) for c in LATIN_EXTRA]
    text = ASCII + [cp for cp in used_chars() if cp not in extra]
    symbols = LV_SYMBOLS + EXTRA_SYMBOLS
    digits = [ord(c) for c in "0123456789.-+:% "]
    level = [ord(c) for c in "优良较差很-"]
    cjk = [cp for cp in gb2312_level1() if cp not in set(text)]
    print(f"界面用到 {len(text) - len(ASCII)} 个非 ASCII 字符；后备字库 {len(cjk)} 字")
    print(f"正文字体 {medium.name}；粗体 {bold.name}")
    check_coverage(medium, text, "正文")
    check_coverage(bold, text + digits + level, "粗体")
    check_coverage(medium, cjk, "后备字库")
    check_coverage(fa, symbols, "图标")
    check_coverage(latin, extra, "补充字符")

    js = ensure_tool(args.tool_dir)
    OUT.mkdir(parents=True, exist_ok=True)
    convert(js, "am_font_22", 22, 4, [(medium, text), (latin, extra), (fa, symbols)])
    convert(js, "am_font_28", 28, 4, [(medium, text), (latin, extra), (fa, symbols)], fallback="am_font_cjk_28")
    convert(js, "am_font_36", 36, 4, [(bold, text), (latin, extra)])
    convert(js, "am_font_num_56", 56, 4, [(bold, digits)])
    convert(js, "am_font_lvl_96", 96, 4, [(bold, level)])
    convert(js, "am_font_cjk_28", 28, 2, [(medium, cjk)], kerning=False)


if __name__ == "__main__":
    main()
