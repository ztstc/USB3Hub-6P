#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
按"字号 × 实际用字"拆字符集，产出 cs_*.txt。

背景：之前每个字号都打包了 460 个汉字，62px 一份就 720 KB。
字形数据 = 字数 × (字号² × bpp / 8)，所以大字号的字符集必须极窄。

本脚本只负责**算字符集和预估体积**，真正调用 lv_font_conv 的是 make-fonts.sh
（Python 在 Windows 上直接拉起 npm 的 sh 包装脚本会报 WinError 193）。

用法：
    python make-fonts.py     # 生成 cs_digit.txt / cs_num.txt / cs_cjk.txt 并打印预估
"""
import io
import os
import sys

DIGIT = "0123456789:"
NUM = "0123456789\u00b0-.%"
# 端口页 20px 粗体要显示的少量中文/符号；只补这几个，避免把 469 汉字全塞进 20px
# 2026-12：补「台电脑这」——远程开机页首行「这台电脑」用 fontb_20，
# 缺这三个字会在屏上显示三个方框（用户看到的就是"开机页面有几个 tofu"）。
PORT = "仅供电过载已关闭空闲断电—限台电脑这"

# (文件名, 字号, 西文字体, 字符档, bpp)
SPECS = [
    ("fontl_62", 62, "segoeuil.ttf", "digit", 4),
    ("font_34",  34, "segoeui.ttf",  "num",   4),
    ("fontb_34", 34, "seguisb.ttf",  "digit", 4),   # 配对码 4 位数字
    ("font_24",  24, "segoeui.ttf",  "ascii", 4),
    ("fontb_24", 24, "seguisb.ttf",  "ascii", 4),
    ("font_20",  20, "segoeui.ttf",  "ascii", 4),
    ("fontb_20", 20, "seguisb.ttf",  "cjkport", 4),
    # 端口页 amp 行「空闲/断电」也要粗体中文，与同行 0.15A 的 Semibold 对齐；
    # 只补 13 个端口中文，不把 351 汉字塞进 16px
    ("fontb_16p", 16, "seguisb.ttf", "cjkport", 4),
    ("font_16",  16, "segoeui.ttf",  "cjk",   4),
    ("fontb_16", 16, "seguisb.ttf",  "cjk",   4),
    ("font_14",  14, "segoeui.ttf",  "cjk",   4),
    ("fontb_14", 14, "seguisb.ttf",  "cjk",   4),
    ("font_12",  12, "segoeui.ttf",  "cjk",   4),
    ("fontb_12", 12, "seguisb.ttf",  "cjk",   4),
]

KIND_NAME = {"digit": "仅数字+冒号", "num": "数字+符号", "ascii": "ASCII",
             "cjk": "ASCII+汉字", "cjkport": "ASCII+端口中文"}


def main():
    if not os.path.exists("symbols.txt"):
        sys.exit("找不到 symbols.txt：先在 sim 目录跑一遍字符提取")

    raw = io.open("symbols.txt", encoding="utf-8").read()
    cjk = "".join(c for c in raw if ord(c) > 0x7F)

    io.open("cs_digit.txt", "w", encoding="utf-8", newline="").write(DIGIT)
    io.open("cs_num.txt",   "w", encoding="utf-8", newline="").write(NUM)
    io.open("cs_cjk.txt",   "w", encoding="utf-8", newline="").write(cjk)
    io.open("cs_port.txt",  "w", encoding="utf-8", newline="").write(PORT)

    total = 0
    print("%-10s %6s %-12s %10s" % ("字库", "字号", "字符集", "预估体积"))
    print("-" * 44)
    for name, size, _latin, kind, bpp in SPECS:
        n = {"digit": len(DIGIT), "num": len(NUM), "ascii": 96,
             "cjk": 96 + len(cjk), "cjkport": 96 + len(PORT)}[kind]
        kb = n * (size * size * bpp / 8) / 1024
        total += kb
        print("%-10s %5dpx %-12s %8.1f KB" % (name, size, KIND_NAME[kind], kb))
    print("-" * 44)
    print("%-10s %6s %-12s %8.1f KB (%.2f MB)" % ("合计", "", "", total, total / 1024))
    print("\n汉字 %d 个，端口 20px 补 %d 个；字符集已写入 cs_digit/cs_num/cs_cjk/cs_port.txt"
          % (len(cjk), len(PORT)))
    print("接着跑：./make-fonts.sh")


if __name__ == "__main__":
    main()
