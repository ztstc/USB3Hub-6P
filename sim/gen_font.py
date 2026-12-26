#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""Windows 上生成单个 LVGL 字库（等价于 make-fonts.sh 的单个 gen 调用）。

为什么需要它：
  PowerShell 把中文参数传给 native 程序时按控制台代码页转码，`--symbols 台电脑`
  里的汉字会变成 `?`，生成的字库悄悄缺字。Python 的 subprocess 用
  CreateProcessW 传 UTF-16，Node 能正确收到原文 —— 这是最省事的绕法。

用法：
    python gen_font.py --name fontb_20 --size 20 --latin seguisb.ttf --kind cjkport
    python gen_font.py --name font_16 --size 16 --latin segoeui.ttf --kind cjk

kind: digit / num / ascii / cjk / cjkfull / cjkport（与 make-fonts.py 相同）
"""
import io
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FONT_DIR = os.path.join(HERE, "fonts")
WIN_FONTS = "C:/Windows/Fonts"


def node_modules_root():
    # npm 在 Windows 上是 .cmd，CreateProcess 不能直接执行，走 shell。
    out = subprocess.check_output("npm root -g", shell=True, text=True).strip()
    return out


def build_args(name, size, latin, kind, bpp=4):
    args = [
        "node",
        os.path.join(node_modules_root(), "lv_font_conv", "lv_font_conv.js"),
        "--font", "%s/%s" % (WIN_FONTS, latin),
    ]
    cjk = io.open(os.path.join(HERE, "cs_cjk.txt"), encoding="utf-8").read().strip()
    gbfull = io.open(os.path.join(HERE, "cs_gb2312.txt"), encoding="utf-8").read().strip()
    digit = io.open(os.path.join(HERE, "cs_digit.txt"), encoding="utf-8").read().strip()
    nums = io.open(os.path.join(HERE, "cs_num.txt"), encoding="utf-8").read().strip()
    port = io.open(os.path.join(HERE, "cs_port.txt"), encoding="utf-8").read().strip()

    if kind == "digit":
        args += ["--symbols", digit]
    elif kind == "num":
        args += ["--symbols", nums]
    elif kind == "ascii":
        args += ["--range", "0x20-0x7F"]
    elif kind == "cjk":
        args += ["--range", "0x20-0x7F",
                 "--font", "%s/Deng.ttf" % WIN_FONTS, "--symbols", cjk]
    elif kind == "cjkfull":
        args += ["--range", "0x20-0x7F",
                 "--font", "%s/Deng.ttf" % WIN_FONTS, "--symbols", gbfull]
    elif kind == "cjkport":
        args += ["--range", "0x20-0x7F",
                 "--font", "%s/Dengb.ttf" % WIN_FONTS, "--symbols", port]
    else:
        sys.exit("unknown kind: %s" % kind)

    args += ["--size", str(size), "--bpp", str(bpp), "--format", "lvgl",
             "-o", os.path.join(FONT_DIR, name + ".c"),
             "--lv-include", "lvgl.h", "--no-compress"]
    return args


def main():
    import argparse
    p = argparse.ArgumentParser()
    p.add_argument("--name", required=True)
    p.add_argument("--size", type=int, required=True)
    p.add_argument("--latin", required=True)
    p.add_argument("--kind", required=True)
    p.add_argument("--bpp", type=int, default=4)
    a = p.parse_args()

    args = build_args(a.name, a.size, a.latin, a.kind, a.bpp)
    print("生成 %s（%dpx, %s）..." % (a.name, a.size, a.kind))
    r = subprocess.run(args, cwd=HERE)
    if r.returncode != 0:
        sys.exit("lv_font_conv 失败: %d" % r.returncode)

    out = os.path.join(FONT_DIR, a.name + ".c")
    s = io.open(out, encoding="utf-8").read()
    # 自检：中文参数确实传进去了，而不是变成 '?'
    if a.kind in ("cjk", "cjkfull", "cjkport"):
        target = {"cjk": "中", "cjkfull": "中", "cjkport": "台"}[a.kind]
        ok = target in s
        print("  %-10s %d KB  中文自检(%s): %s" % (
            a.name, os.path.getsize(out) // 1024, target, "OK" if ok else "FAILED"))
        if not ok:
            sys.exit(1)


if __name__ == "__main__":
    main()
