#!/usr/bin/env python3
"""Capture the HUB screen over its vendor HID channel (no COM port needed).

Firmware 0.9.8+ answers {"t":"dbg","cmd":"shot_hid","s":2} with small NDJSON
chunks on the same HID pipe used by the USBHub desktop app. This is the visual
regression path for HID-only firmware builds.

Usage:
    python tools/hid_shot.py tmp/hub_deepseek.png
    python tools/hid_shot.py tmp/hub_whale.png --step 2
"""

import argparse
import sys
import time
from pathlib import Path

from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hid_flash import HidLink  # noqa: E402


def decode_rgb565(w, h, rows):
    img = Image.new("RGB", (w, h))
    px = img.load()
    for y, row in enumerate(rows):
        for x in range(w):
            v = int(row[x * 4:(x + 1) * 4], 16)
            px[x, y] = (
                ((v >> 11) & 0x1F) * 255 // 31,
                ((v >> 5) & 0x3F) * 255 // 63,
                (v & 0x1F) * 255 // 31,
            )
    return img


def capture(step=2, timeout=45.0):
    link = HidLink()
    try:
        link.write(('{"t":"dbg","cmd":"shot_hid","s":%d}\n' % step).encode())
        deadline = time.time() + timeout
        w = h = 0
        rows = None
        while time.time() < deadline:
            msg = link.read_line(timeout=1.0)
            if not msg or msg.get("t") != "shot_hid":
                continue
            ev = msg.get("ev")
            if ev == "begin":
                w, h = int(msg.get("w", 0)), int(msg.get("h", 0))
                if w <= 0 or h <= 0 or w > 560 or h > 170:
                    raise RuntimeError("bad screenshot size %dx%d" % (w, h))
                rows = [dict() for _ in range(h)]
            elif ev == "data" and rows is not None:
                y = int(msg.get("row", -1))
                x = int(msg.get("x", -1))
                n = int(msg.get("n", 0))
                hexdata = str(msg.get("hex", ""))
                if 0 <= y < h and x >= 0 and n > 0 and len(hexdata) == n * 4:
                    rows[y][x] = (n, hexdata)
            elif ev == "end" and rows is not None:
                packets = []
                for y in range(h):
                    covered_px = 0
                    row = []
                    for x in sorted(rows[y]):
                        if x != covered_px:
                            raise RuntimeError("row %d has a gap at x=%d" % (y, covered_px))
                        n, data = rows[y][x]
                        if len(data) != n * 4:
                            raise RuntimeError("row %d has a short chunk at x=%d" % (y, x))
                        row.append(data)
                        covered_px += n
                    s = "".join(row)
                    if covered_px != w or len(s) != w * 4:
                        raise RuntimeError("row %d is %d hex chars, expected %d"
                                           % (y, len(s), w * 4))
                    packets.append(s)
                return decode_rgb565(w, h, packets)
        raise TimeoutError("HID screenshot timed out (received %s of %s rows)"
                           % (sum(1 for d in rows if d) if rows else 0, h))
    finally:
        link.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("out", nargs="?", default="tmp/hub_shot.png")
    ap.add_argument("--step", type=int, default=2,
                    help="pixel sampling step; use 2 for a quick layout shot")
    ap.add_argument("--timeout", type=float, default=45.0)
    a = ap.parse_args()
    img = capture(max(1, a.step), a.timeout)
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    img.save(out)
    print("saved %s (%dx%d)" % (out, img.width, img.height))


if __name__ == "__main__":
    main()
