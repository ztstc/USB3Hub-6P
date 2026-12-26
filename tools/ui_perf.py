#!/usr/bin/env python3
"""Read HUB UI performance counters over the vendor HID channel.

Requires firmware 0.9.12+ (`{"t":"dbg","cmd":"perf"}`). Stop the desktop app
first (or expect its HID reader to share reports).  Example:
    python tools/ui_perf.py --wait 5
"""
import argparse
import json
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hid_flash import HidLink  # noqa: E402


def send(obj, until=None, timeout=3.0):
    link = HidLink()
    try:
        link.write((json.dumps(obj) + "\n").encode())
        end = time.time() + timeout
        while time.time() < end:
            msg = link.read_line(0.25)
            if msg and (until is None or msg.get("t") == until):
                return msg
    finally:
        link.close()
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--wait", type=float, default=5.0)
    ap.add_argument("--page", type=int)
    ap.add_argument("--reset", action="store_true", default=True)
    ap.add_argument("--no-reset", dest="reset", action="store_false")
    args = ap.parse_args()
    if args.page is not None:
        send({"t": "ctl", "id": "perf-goto", "act": "goto", "page": args.page}, "ctl_ack")
        time.sleep(0.8)
    first = send({"t": "dbg", "cmd": "perf", "reset": args.reset}, "perf")
    if not first:
        raise SystemExit("no perf reply (firmware < 0.9.12 or HUB busy?)")
    time.sleep(args.wait)
    snap = send({"t": "dbg", "cmd": "perf"}, "perf")
    print(json.dumps(snap or {"error": "no reply"}, ensure_ascii=False))


if __name__ == "__main__":
    main()

