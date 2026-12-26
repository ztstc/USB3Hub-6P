#!/usr/bin/env python3
"""USBHub HID self-flashing helper.

Sends ctl/download over the HID vendor channel, waits for the ESP32-S3 ROM
USB-Serial/JTAG port, flashes an app image at 0x20000, then runs the app.
"""
import argparse
import json
import os
import subprocess
import sys
import time

import hid
import serial.tools.list_ports

HID_VID = 0x303A
HID_PID = 0x4004
ROM_PID = 0x1001
ROM_PIDS = (0x1001, 0x0009)   # forced-download may enumerate as OTG PID 0009
ESPRESSIF_PY = r"D:\ESP\Tools\Espressif\python_env\idf6.0_py3.11_env\Scripts\python.exe"


class HidLink:
    def __init__(self):
        devs = [d for d in hid.enumerate(HID_VID)
                if d.get("product_string") == "USBHub 6-Port"
                and d.get("usage_page") == 0xFF00]
        if not devs:
            raise RuntimeError("USBHub HID device not found")
        self.dev = hid.device()
        self.dev.open_path(devs[0]["path"])
        self.buf = bytearray()

    def write(self, data: bytes):
        for off in range(0, len(data), 62):
            chunk = data[off:off + 62]
            rep = bytearray(64)
            rep[0] = len(chunk)
            rep[1] = 0
            rep[2:2 + len(chunk)] = chunk
            self.dev.write(b"\x00" + bytes(rep))

    def read_line(self, timeout=3.0):
        end = time.time() + timeout
        while time.time() < end:
            while b"\n" in self.buf:
                raw, _, rest = self.buf.partition(b"\n")
                self.buf = bytearray(rest)
                try:
                    return json.loads(raw.decode("utf-8", "replace"))
                except Exception:
                    continue
            d = self.dev.read(64, timeout_ms=200)
            if d:
                n = d[0] | (d[1] << 8)
                if 0 < n <= 62 and 2 + n <= len(d):
                    self.buf.extend(d[2:2 + n])
        return None

    def close(self):
        try:
            self.dev.close()
        except Exception:
            pass


def find_com(pid):
    for p in serial.tools.list_ports.comports():
        if p.vid == HID_VID and (p.pid == pid or (pid == ROM_PID and p.pid in ROM_PIDS)):
            return p.device
    return None


def wait_for_com(pid, timeout=12.0, absent=False):
    end = time.time() + timeout
    while time.time() < end:
        port = find_com(pid)
        if absent and not port:
            return None
        if not absent and port:
            return port
        time.sleep(0.2)
    return None


def run_esptool(port, args, before="no-reset", after="no-reset"):
    cmd = [ESPRESSIF_PY, "-m", "esptool", "-p", port, "-b", "460800",
           "--before", before, "--after", after] + args
    print("[hid_flash] " + " ".join(cmd), flush=True)
    r = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.returncode != 0:
        if after == "watchdog-reset" and "Hash of data verified" in r.stdout:
            # esptool sometimes throws a serial exception because the watchdog
            # resets the USB device before it can close the handle; the flash
            # itself was already verified.
            return r.stdout
        sys.stderr.write(r.stdout[-1500:] + "\n" + r.stderr[-1500:] + "\n")
        raise RuntimeError("esptool failed: %s" % " ".join(args[:2]))
    return r.stdout


def enter_download():
    link = HidLink()
    try:
        link.write(b'{"t":"ctl","id":"self-flash","act":"download"}\n')
        end = time.time() + 5.0
        while time.time() < end:
            msg = link.read_line(timeout=1.0)
            if msg and msg.get("t") == "ctl_ack":
                print("[hid_flash] ctl_ack", msg, flush=True)
                break
            if not find_com(HID_PID):
                break
    finally:
        link.close()
    port = wait_for_com(ROM_PID, timeout=12.0)
    if not port:
        raise RuntimeError("ROM download port not found")
    print("[hid_flash] ROM port", port, flush=True)
    return port


def flash_bin(bin_path, run_after=True):
    if not os.path.isfile(bin_path):
        raise RuntimeError("firmware not found: " + bin_path)
    port = enter_download()
    run_esptool(port, ["write-flash", "--flash-mode", "dio", "--flash-size", "16MB",
                       "--flash-freq", "80m", "0x20000", bin_path],
                before="no-reset", after="watchdog-reset" if run_after else "no-reset")
    # wait for HID app to come back
    end = time.time() + 12.0
    while time.time() < end:
        if [d for d in hid.enumerate(HID_VID, HID_PID) if d.get("product_string") == "USBHub 6-Port"]:
            print("[hid_flash] HID app is back", flush=True)
            return True
        time.sleep(0.3)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin")
    ap.add_argument("--no-run", action="store_true")
    a = ap.parse_args()
    ok = flash_bin(a.bin, run_after=not a.no_run)
    print("flash_hid_ok=", ok)
    sys.exit(0 if ok else 2)


if __name__ == "__main__":
    main()
