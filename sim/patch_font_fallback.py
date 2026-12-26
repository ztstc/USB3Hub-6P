#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""给 14/16/20/24px 字库挂上 12px 全量字库作为 fallback。

背景：
  font_12 / fontb_12 已经是 GB2312 全字库（7444 字），而 14/16px 只裁了
  界面静态文案用到的 558 字。一旦出现动态中文（SSID、城市名、天气词、
  新文案）在 14/16px 上，就会显示方框（tofu）。

  LVGL 9 的 lv_font_t 自带 fallback 字段：主字库找不到字形时会递归去
  fallback 里找，并用 fallback 的位图绘制。于是：

    · 常见字仍按 14/16px 渲染（清晰度不变）
    · 生僻字自动退回 12px（略小，但**不是方框**）
    · 不增加任何字模数据，flash 占用只多 6 个指针

  这比"把 14/16px 也做成全字库"省约 3.2MB —— 那会把 bin 顶到 6MB 分区上限。

用法：python patch_font_fallback.py
      （make-fonts.sh 生成完字库后会自动调用）
"""
import io
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
FONT_DIR = os.path.join(HERE, "..", "firmware", "hub", "components", "ui", "fonts")

# 主字库 -> fallback。粗体配粗体，避免退回后字重明显变细。
MAP = {
    "font_14":    "font_12",
    "font_16":    "font_12",
    "font_20":    "font_12",
    "font_24":    "font_12",
    "fontb_14":   "fontb_12",
    "fontb_16":   "fontb_12",
    "fontb_16p":  "fontb_12",
    "fontb_20":   "fontb_12",
    "fontb_24":   "fontb_12",
}


def patch(name, fb):
    path = os.path.join(FONT_DIR, name + ".c")
    if not os.path.exists(path):
        return "missing"
    s = io.open(path, encoding="utf-8").read()
    if ".fallback = &" in s:
        return "already"
    if ".fallback = NULL," not in s:
        return "no-fallback-field"

    guard = "#if %s" % name.upper()
    m = re.search(r"(?m)^%s\s*\n" % re.escape(guard), s)
    if not m:
        # lv_font_conv 新版可能不写 #if FONT_XX，退化为插在第一个 include 之后
        m = re.search(r"(?m)^#endif\s*\n", s)
        if not m:
            return "no-anchor"
        ins_at = m.end()
    else:
        ins_at = m.end()

    decl = ("/* 缺字时退回 12px 全量字库（由 sim/patch_font_fallback.py 注入） */\n"
            "extern const lv_font_t %s;\n\n" % fb)
    s = s[:ins_at] + decl + s[ins_at:]
    s = s.replace(".fallback = NULL,", ".fallback = &%s," % fb, 1)

    io.open(path, "w", encoding="utf-8", newline="").write(s)
    return "patched"


def main():
    ok = bad = 0
    for name, fb in sorted(MAP.items()):
        r = patch(name, fb)
        if r in ("patched", "already"):
            ok += 1
            print("  %-10s -> %-10s %s" % (name, fb, r))
        else:
            bad += 1
            print("  %-10s -> %-10s FAILED (%s)" % (name, fb, r))
    print("完成：%d 个已挂 fallback，%d 个失败" % (ok, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
