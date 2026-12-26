#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""USB Hub 调试小工具（COM3 / UART0）。

固件把 UART0 也接成了 dbg 命令通道（详见 docs/自动化测试通道-2026-12-10.md），
所以这个脚本既能在 CH343 的 COM3 上抓屏，也能在没枚举 USB CDC 的 demo 板上
注入点击/滑动。更完整的自动化回归见 tools/ui_auto_test.py。

用法：
    python tools/shot.py state
    python tools/shot.py hits
    python tools/shot.py shot                 # 整屏到 tmp/shot.png
    python tools/shot.py shot 2 tmp/s.png     # step=2（1/4 数据量）
    python tools/shot.py tap 120 80
    python tools/shot.py tap_text 显示与亮度
    python tools/shot.py swipe 500 85 40 85
    python tools/shot.py simoff               # 关闭注入，恢复真实触摸
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hubdev import HubDevice  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", default="COM3")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("cmd", choices=["state", "hits", "shot", "tap", "tap_text", "swipe", "simoff"])
    ap.add_argument("args", nargs="*")
    a = ap.parse_args()

    with HubDevice(a.port, a.baud) as d:
        if a.cmd == "state":
            print(d.state())
        elif a.cmd == "hits":
            for h in d.hits():
                print("%4d,%3d  %3dx%-3d  %s" % (h["x"], h["y"], h["w"], h["h"], h["text"]))
        elif a.cmd == "shot":
            step = int(a.args[0]) if a.args else 1
            out = Path(a.args[1]) if len(a.args) > 1 else Path("tmp/shot.png")
            out.parent.mkdir(parents=True, exist_ok=True)
            img = d.shot(step=step)
            img.save(out)
            print("已保存 %s (%dx%d)" % (out, img.width, img.height))
        elif a.cmd == "tap":
            x, y = int(a.args[0]), int(a.args[1])
            ms = int(a.args[2]) if len(a.args) > 2 else 60
            d.tap(x, y)
            print("tap done", x, y, ms)
        elif a.cmd == "tap_text":
            print("tap_text ->", d.tap_text(a.args[0]))
        elif a.cmd == "swipe":
            x1, y1, x2, y2 = (int(v) for v in a.args[:4])
            ms = int(a.args[4]) if len(a.args) > 4 else 260
            d.swipe(x1, y1, x2, y2, ms)
            print("swipe done")
        elif a.cmd == "simoff":
            d.send({"t": "dbg", "cmd": "touch", "off": 1})
            print("触摸注入已关闭")
    return 0


if __name__ == "__main__":
    sys.exit(main())
