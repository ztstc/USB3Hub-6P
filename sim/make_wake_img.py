#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""
生成「开机按钮」图片资源，一份像素数据同时供两处使用：

  docs/ui-prototype.html  -> PNG（内嵌 data URI，脚本自动写回 <script id="wake-assets">）
  sim/wake_img.c          -> LVGL 的 lv_image_dsc_t（RGB565 常量数组）

为什么是 RGB565 而不是 ARGB8888：
  页面底色固定 C_BG(#0E1013)，按钮四角填同色即可当"透明"，
  数据体积减半，也避开 LVGL 9 在 16bit 屏上的 alpha 混合/字节序坑。

用法：cd sim && python make_wake_img.py
"""
import io
import os
import re
import math
import json
import zlib
import struct
import base64

W = H = 72
CX = CY = 36
SS = 4                                   # 4x4 超采样抗锯齿
BG = (0x0E, 0x10, 0x13)                 # C_BG，四角填充色

CFG = {
    "normal": {"inner": (0x23, 0x29, 0x31), "outer": (0x10, 0x14, 0x18),
               "rim": (0x8A, 0x68, 0x26), "sym": (0xF2, 0xB3, 0x3D)},
    "press":  {"inner": (0x3E, 0x30, 0x14), "outer": (0x1C, 0x16, 0x09),
               "rim": (0xF2, 0xB3, 0x3D), "sym": (0xFF, 0xD2, 0x7A)},
    "on":     {"inner": (0x16, 0x2B, 0x21), "outer": (0x0B, 0x19, 0x13),
               "rim": (0x2B, 0x7A, 0x55), "sym": (0x7F, 0xE0, 0xB0)},
}


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t + 0.5) for i in range(3))


def sample(px, py, cfg):
    dx, dy = px - CX, py - CY
    d = math.hypot(dx, dy)
    if d > 35.5:
        return (0, 0, 0, 0)

    t = min(d / 35.0, 1.0)
    col = lerp(cfg["inner"], cfg["outer"], t)

    # 外描边 + 内侧细圈
    if 32.6 <= d <= 34.4:
        col = lerp(col, cfg["rim"], 0.85)
    if 28.0 <= d <= 28.8:
        col = lerp(col, cfg["rim"], 0.22)

    # 电源符号：开口圆环（缺口 230°~310°，正对 12 点）+ 顶部竖杠
    a = (math.degrees(math.atan2(dy, dx)) + 360.0) % 360.0
    gap = 230.0 <= a <= 310.0
    if abs(d - 15.0) <= 1.7 and not gap:
        col = cfg["sym"]
    if abs(dx) <= 1.7 and -19.0 <= dy <= -4.0:
        col = cfg["sym"]

    alpha = 255 if d <= 34.5 else max(0, int(255 * (35.5 - d)))
    return (col[0], col[1], col[2], alpha)


def render(cfg):
    """返回 RGBA bytearray，做 4x4 超采样并按 alpha 加权平均（非预乘输出）"""
    buf = bytearray(W * H * 4)
    for y in range(H):
        for x in range(W):
            sr = sg = sb = sa = 0
            for sy in range(SS):
                for sx in range(SS):
                    r, g, b, a = sample(x + (sx + .5) / SS, y + (sy + .5) / SS, cfg)
                    sr += r * a
                    sg += g * a
                    sb += b * a
                    sa += a
            o = (y * W + x) * 4
            if sa == 0:
                buf[o:o + 4] = bytes(BG) + b"\xff"   # 四角：不透明底色
            else:
                buf[o:o + 4] = bytes((sr // sa, sg // sa, sb // sa, sa // (SS * SS)))
    return buf


def chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xffffffff))


def make_png(rgba):
    raw = bytearray()
    for y in range(H):
        raw.append(0)
        raw.extend(rgba[y * W * 4:(y + 1) * W * 4])
    ihdr = struct.pack(">IIBBBBB", W, H, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def rgb565(r, g, b):
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def c_map(name, rgba):
    """LVGL RGB565：uint16_t 数组，little-endian 下内存布局正好是 lv_color16_t"""
    vals = []
    for i in range(W * H):
        r, g, b, a = rgba[i * 4:i * 4 + 4]
        if a < 128:
            r, g, b = BG
        vals.append(rgb565(r, g, b))
    lines = ["static const uint16_t %s_map[%d] = {" % (name, W * H)]
    for i in range(0, len(vals), 12):
        lines.append("    " + "".join("0x%04X," % v for v in vals[i:i + 12]))
    lines.append("};")
    return "\n".join(lines)


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    imgs = {k: render(v) for k, v in CFG.items()}

    # 1) C 资源
    parts = ["/* 由 make_wake_img.py 生成，请勿手改 */",
             '#include "lvgl.h"', '#include "wake_img.h"', ""]
    for k in ("normal", "press", "on"):
        parts.append(c_map("wake_" + k, imgs[k]))
        parts.append("")
    for k in ("normal", "press", "on"):
        parts += [
            "const lv_image_dsc_t wake_img_%s = {" % k,
            "    .header = { .magic = LV_IMAGE_HEADER_MAGIC,",
            "                 .cf = LV_COLOR_FORMAT_RGB565,",
            "                 .w = %d, .h = %d, .stride = %d * 2 }," % (W, H, W),
            "    .data_size = sizeof(wake_%s_map)," % k,
            "    .data = (const uint8_t *)wake_%s_map," % k,
            "};", ""]
    io.open(os.path.join(here, "wake_img.c"), "w", encoding="utf-8",
            newline="\n").write("\n".join(parts))

    hdr = ("#ifndef WAKE_IMG_H\n#define WAKE_IMG_H\n"
           '#include "lvgl.h"\n\n'
           "extern const lv_image_dsc_t wake_img_normal;\n"
           "extern const lv_image_dsc_t wake_img_press;\n"
           "extern const lv_image_dsc_t wake_img_on;\n\n"
           "#endif\n")
    io.open(os.path.join(here, "wake_img.h"), "w", encoding="utf-8",
            newline="\n").write(hdr)

    # 2) PNG + base64，写回 HTML 的 <script id="wake-assets">
    assets = {}
    adir = os.path.join(here, "..", "docs", "assets")
    if not os.path.isdir(adir):
        os.makedirs(adir)
    for k, rgba in imgs.items():
        png = make_png(rgba)
        io.open(os.path.join(adir, "wake_%s.png" % k), "wb").write(png)
        assets[k] = "data:image/png;base64," + base64.b64encode(png).decode("ascii")

    html_path = os.path.join(here, "..", "docs", "ui-prototype.html")
    html = io.open(html_path, encoding="utf-8").read()
    block = ('<script id="wake-assets">\nvar WAKE_IMG = ' +
             json.dumps(assets, ensure_ascii=False) + ";\n</script>")
    if 'id="wake-assets"' in html:
        html = re.sub(r'<script id="wake-assets">.*?</script>', lambda m: block,
                      html, count=1, flags=re.S)
    elif "<!--WAKE_IMG_DATA-->" in html:
        html = html.replace("<!--WAKE_IMG_DATA-->", block, 1)
    else:
        html = html.replace("</body>", block + "\n</body>", 1)
    io.open(html_path, "w", encoding="utf-8", newline="").write(html)

    for k, v in assets.items():
        print("  %-7s png %5d B  base64 %5d B" % (k, len(base64.b64decode(v.split(",")[1])), len(v)))
    print("已写出 sim/wake_img.c / wake_img.h / docs/assets/wake_*.png，并内嵌回 HTML")


if __name__ == "__main__":
    main()
