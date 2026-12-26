#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""重新提取 HTML 原型 + LVGL main.c 里**真正会渲染**的非 ASCII 字符。

用途：新增页面/文案后，先跑本脚本更新 symbols.txt，再跑 make-fonts.py +
make-fonts.sh 重建字库，否则新汉字会在 LVGL 里显示成方框（tofu）。

重要：不能简单地把源码全文的非 ASCII 都塞进字库。main.c 里有大量中文
注释（"←"、"§"、"├─" 这类画结构树的符号、章节引用、实现说明），HTML 里
也有 CSS/JS 注释。它们永远不会显示，却会按 汉字数 × 字号² 撑大 12/14/16px
三套 CJK 字库。实测 644 个字符里有 293 个（45%）只来自注释。

因此本脚本先剥离注释，再取字符集。剥离原则是"宁可多留、不能少留"：
HTML 的行尾 // 注释可能残留，多留几个字符只会让字库略大，不会出方框。
"""
import io
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
SRCS = [
    os.path.join(HERE, "..", "docs", "ui-prototype.html"),
    os.path.join(HERE, "main.c"),
]

# ⚠ **固件源码必须一起扫**。
# 原来只扫上面两个文件（HTML 原型 + 模拟器 main.c），
# 而真正上屏的文案在 firmware/hub/components/ui/src/*.c 里 ——
# 结果字库里缺了 770 个汉字，屏上大量 tofu（"上位机未上[]"、
# "异常提示[][]"、"5053mV 未[]手" 都是这么来的）。
# 固件里的注释会被 strip_comments 剥掉，不会白占字库空间。
_FW_UI = os.path.join(HERE, "..", "firmware", "hub", "components", "ui", "src")
for _f in sorted(os.listdir(_FW_UI)):
    if _f.endswith(".c"):
        SRCS.append(os.path.join(_FW_UI, _f))


def strip_comments(text, is_c):
    # 块注释 /* ... */：C 与 HTML 内嵌的 CSS/JS 都适用
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    if is_c:
        # C 行注释：安全，C 里没有 "http://" 这种会被误伤的写法
        text = re.sub(r"//[^\n]*", "", text)
    else:
        # HTML 注释
        text = re.sub(r"<!--.*?-->", "", text, flags=re.S)
        # 只去掉整行以 // 开头的 JS 注释；不去行尾注释，避免误伤 URL
        text = re.sub(r"(?m)^\s*//[^\n]*", "", text)
    return text


def non_ascii(text):
    return set(ch for ch in text if ord(ch) > 0x7F)


raw_chars, vis_chars = set(), set()
for path in SRCS:
    raw = io.open(path, encoding="utf-8").read()
    is_c = path.endswith(".c")
    raw_chars |= non_ascii(raw)
    vis_chars |= non_ascii(strip_comments(raw, is_c))

# ---------------- 固定字符集（必留）----------------
# 只扫源码会漏掉"运行时才出现"的字：天气现象词、提示文案等是由接口返回或
# 分支决定，源码里没写死就扫不到。等接上真实数据才发现 tofu 时，
# 用户看到的是方框，而排查要重跑整套字库脚本。
#
# 这里把未来**必然**会用到的字显式列出来。宁可多几个字（每个 CJK 字形
# 在 12px 下约 40 字节，多 100 字也才 4KB），也不能让界面出方框。
FIXED_CJK = (
    # 天气现象（接口盒子 weather1/weather2 的全部取值）
    "晴阴多云小雨中大雨暴雨阵雷雪夹转"
    # 风与体感
    "风力级东南西北微风湿体感"
    # 天气页/配网页文案
    "天气源未配置网页填写定位失败重试数据过期更新"
    # 温度单位与符号
    "温度湿气压"
    # 城市页的分类名（「直辖市」是与省份平级的一个分类）
    "直辖市省份自治区"
)

# 只收 CJK 汉字（不把全角标点塞进来，它们由 ASCII 段覆盖）
vis_chars |= set(ch for ch in FIXED_CJK if 0x4E00 <= ord(ch) <= 0x9FFF)

out = "".join(sorted(vis_chars))
io.open(os.path.join(HERE, "symbols.txt"), "w",
        encoding="utf-8", newline="").write(out)
print("源码全文非 ASCII     : %d 个" % len(raw_chars))
print("可见文案非 ASCII     : %d 个 -> symbols.txt" % len(out))
print("注释剔除（不渲染）   : %d 个，省下约 45%% 的 CJK 字形数据" %
      len(raw_chars - vis_chars))
print("接着跑：python make-fonts.py && ./make-fonts.sh && cmake -G Ninja -B build . && ninja -C build")
