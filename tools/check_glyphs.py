"""字形覆盖检查：确认 UI 源码里用到的字符都能被对应字号的字库渲染。

为什么需要这一步：
  firmware/hub/components/ui/fonts/*.c 是按**固定字符集**预生成的点阵字库。
  字号不对或缺字时，屏上不会报错，只是显示成方块 —— 这种问题只有上板才看得见。
  所以在编译前用脚本对齐一遍，比上板后肉眼找方块可靠得多。

2026-12 起 14/16/20/24px 字库挂了 12px 全量字库作为 fallback
（见 sim/patch_font_fallback.py）。本脚本沿 fallback 链判断覆盖，
所以不再把"主字库没裁到、但 fallback 有"的字误报为缺字。

用法：python tools/check_glyphs.py
"""
import io
import os
import re
import glob
import sys


def parse_font(path):
    """返回 (显式字符集, fallback 字体名或 None)。

    注意字库里 ASCII 是用 `--range 0x20-0x7F` 声明的，不是逐个列在 --symbols 里。
    只解析 --symbols 会把所有英文数字标点都误判成"缺字"，所以 range 也要算进来。
    """
    s = io.open(path, encoding='utf-8').read()
    chars = set()

    # 1) 显式列出的字符
    m = re.search(r'--symbols (.*?) --size', s, re.S)
    if m:
        chars |= set(m.group(1))

    # 2) range 声明的区间（可能出现多次）
    for rm in re.finditer(r'--range (0x[0-9A-Fa-f]+)-(0x[0-9A-Fa-f]+)', s):
        lo = int(rm.group(1), 16)
        hi = int(rm.group(2), 16)
        for c in range(lo, hi + 1):
            chars.add(chr(c))

    # 3) 运行时 fallback（patch_font_fallback.py 注入）
    fm = re.search(r'\.fallback = &(\w+)', s)
    fb = fm.group(1) if fm else None

    return chars, fb


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    fonts = {}
    for f in glob.glob(os.path.join(root, 'firmware/hub/components/ui/fonts/*.c')):
        n = os.path.basename(f)[:-2]
        fonts[n] = parse_font(f)

    if not fonts:
        print('找不到字库文件')
        return 1

    def covered(fname, ch):
        seen = set()
        while fname and fname in fonts and fname not in seen:
            seen.add(fname)
            chars, fb = fonts[fname]
            if ch in chars:
                return True
            fname = fb
        return False

    # 匹配 uiw_text(... &fontX, ...) / uiw_text_c / uiw_text_r
    pat = re.compile(r'uiw_text(?:_c|_r)?\s*\(([^;]*?)&(\w+)\s*,', re.S)
    missing = {}
    src_files = glob.glob(os.path.join(root, 'firmware/hub/components/ui/src/*.c'))

    for fp in src_files:
        src = io.open(fp, encoding='utf-8').read()
        for m in pat.finditer(src):
            args, fname = m.group(1), m.group(2)
            if fname not in fonts:
                continue
            for lm in re.finditer(r'"((?:[^"\\]|\\.)*)"', args):
                lit = lm.group(1)
                if '\\' in lit:
                    continue
                for ch in lit:
                    if not covered(fname, ch):
                        key = (fname, ch)
                        missing.setdefault(key, []).append(os.path.basename(fp))

    print('字库数量: %d（fallback: %d 个）' % (
        len(fonts), sum(1 for _c, fb in fonts.values() if fb)))
    if not missing:
        print('OK 全部字符都能渲染（含 fallback 链）')
        return 0

    print('缺失 %d 处:' % len(missing))
    for (fname, ch), where in sorted(missing.items()):
        files = ','.join(sorted(set(where)))
        print('  %-10s %r  <- %s' % (fname, ch, files))
    return 2


if __name__ == '__main__':
    sys.exit(main())
