#!/usr/bin/env python3
"""USB Hub 调试链路（COM3 / UART0 @921600）。

固件端有两条命令入口：
  · USB CDC（VID 303A）—— 本 demo 板没引出，PC 枚举不到；
  · UART0（CH343 / COM3）—— 本工具走这条。

命令格式（一行一个 JSON，见 hostlink.c on_dbg）：
  {"t":"dbg","cmd":"state"}                 当前页
  {"t":"dbg","cmd":"hits"}                  当前屏所有可点控件（含文字/矩形）
  {"t":"dbg","cmd":"tap","x":..,"y":..}     一次完整点按（60ms）
  {"t":"dbg","cmd":"tap_text","s":"..."}    按按钮文字点它的中心（布局改了也不用改坐标）
  {"t":"dbg","cmd":"swipe","x1":..,"y1":..,"x2":..,"y2":..,"ms":..}
  {"t":"dbg","cmd":"shot","s":1}            导出整屏（SHOTB/SHOTE）
  {"t":"dbg","cmd":"touch","off":1}         关闭触摸注入，恢复真实触摸

截图格式：SHOTB <w> <h>，随后每行 w 个 4 位 hex（RGB565），SHOTE。
"""
import json
import re
import time

import serial
from PIL import Image

PORT = "COM3"
BAUD = 921600


class HubError(RuntimeError):
    pass


class HubDevice:
    def __init__(self, port=PORT, baud=BAUD, timeout=0.2):
        self.ser = serial.Serial()
        self.ser.port = port
        self.ser.baudrate = baud
        self.ser.timeout = timeout
        self.ser.dtr = False          # CH343 的 DTR/RTS 接了 EN/IO0，别乱动
        self.ser.rts = False
        self.buf = b""

    def open(self):
        if not self.ser.is_open:
            self.ser.open()
            time.sleep(0.2)
            self.drain(0.3)
        return self

    def close(self):
        if self.ser.is_open:
            self.ser.close()

    def __enter__(self):
        return self.open()

    def __exit__(self, *a):
        self.close()

    def drain(self, sec=0.2):
        end = time.time() + sec
        while time.time() < end:
            try:
                if not self.ser.read(8192):
                    time.sleep(0.02)
            except serial.SerialException:
                break
        self.buf = b""

    def send(self, obj):
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        self.ser.write(line.encode("utf-8"))
        self.ser.flush()

    def _lines(self, timeout):
        """逐行产出（保留未完成行在 self.buf）。"""
        end = time.time() + timeout
        while time.time() < end:
            chunk = self.ser.read(4096)
            if chunk:
                self.buf += chunk
            while b"\n" in self.buf:
                raw, self.buf = self.buf.split(b"\n", 1)
                yield raw.decode("utf-8", "replace").rstrip("\r")
        if self.buf:
            # 超时也把最后一段吐出来（可能没有换行）
            yield self.buf.decode("utf-8", "replace").rstrip("\r")
            self.buf = b""

    def wait_for(self, pattern, timeout=5.0, collect=None):
        """读到匹配正则的一行为止。collect 为 list 时顺带收集所有行。"""
        rx = re.compile(pattern) if isinstance(pattern, str) else pattern
        for line in self._lines(timeout):
            if collect is not None:
                collect.append(line)
            if rx.search(line):
                return line
        raise HubError("等待 %r 超时（%.1fs）" % (pattern, timeout))

    # ------------------------------------------------------------------
    # 高层命令
    # ------------------------------------------------------------------
    def state(self, timeout=2.0):
        self.send({"t": "dbg", "cmd": "state"})
        line = self.wait_for(r"DBG state page=\d+ in_sub=\d+", timeout)
        m = re.search(
            r"page=(\d+) in_sub=(\d+) sub=(\S+) bright=(\d+) off=(\d+) "
            r"city=(.*?) sel_port=(\d+) wave=(\d+) reset_done=(-?\d+) charge=(\d+) "
            r"auto=(\d+) dcity=(.*?) wcity=(.*?) wtemp=(-?[\d.]+) snap=(\d+) snapok=(\d+) touch=(\d+),(\d+),(\d+) async=(\d+) screenoff=(\d+)$", line)
        if not m:
            raise HubError("state 格式不完整：%r" % line)
        return {
            "page": int(m.group(1)), "in_sub": int(m.group(2)),
            "sub": m.group(3), "bright": int(m.group(4)), "off": int(m.group(5)),
            "city": m.group(6), "sel_port": int(m.group(7)), "wave": int(m.group(8)),
            "reset_done": int(m.group(9)), "charge": int(m.group(10)),
            "auto": int(m.group(11)), "dcity": m.group(12).strip(),
            "wcity": m.group(13).strip(), "wtemp": float(m.group(14)),
            "snap": int(m.group(15)), "snapok": int(m.group(16)),
            "touch": (int(m.group(17)), int(m.group(18)), int(m.group(19))),
            "async": int(m.group(20)), "screenoff": int(m.group(21)),
        }

    def hits(self, timeout=3.0):
        self.send({"t": "dbg", "cmd": "hits"})
        self.wait_for("DBG hits_begin", timeout)
        out = []
        rx = re.compile(r'DBG hit x=(-?\d+) y=(-?\d+) w=(\d+) h=(\d+) text="(.*)"')
        for line in self._lines(timeout):
            if line.startswith("DBG hits_end"):
                break
            m = rx.search(line)
            if m:
                out.append({
                    "x": int(m.group(1)), "y": int(m.group(2)),
                    "w": int(m.group(3)), "h": int(m.group(4)),
                    "text": m.group(5),
                })
        return out

    def tap(self, x, y, timeout=1.5):
        self.send({"t": "dbg", "cmd": "tap", "x": int(x), "y": int(y)})
        self.wait_for(r"DBG tap done", timeout)

    def hold(self, x, y, ms=1500, timeout=4.0):
        self.send({"t": "dbg", "cmd": "hold", "x": int(x), "y": int(y), "ms": int(ms)})
        self.wait_for(r"DBG tap done", timeout)

    def tap_text(self, text, timeout=2.0):
        self.send({"t": "dbg", "cmd": "tap_text", "s": text})
        line = self.wait_for(r'DBG tap_text', timeout)
        if "not_found" in line:
            raise HubError("找不到按钮文字：%s" % text)
        m = re.search(r"-> x=(\d+) y=(\d+)", line)
        if not m:
            raise HubError("tap_text 返回不可解析：%s" % line)
        return int(m.group(1)), int(m.group(2))

    def swipe(self, x1, y1, x2, y2, ms=250, timeout=3.0):
        self.send({"t": "dbg", "cmd": "swipe", "x1": int(x1), "y1": int(y1),
                   "x2": int(x2), "y2": int(y2), "ms": int(ms)})
        self.wait_for(r"DBG swipe done", timeout)

    # ------------------------------------------------------------------
    # 截图
    # ------------------------------------------------------------------
    def shot(self, step=1, timeout=45.0, retries=2):
        """返回 PIL.Image（RGB）。截图中日志会被固件静音，仍按行严格校验。"""
        last_err = None
        for attempt in range(retries + 1):
            try:
                self.drain(0.05)
                self.send({"t": "dbg", "cmd": "shot", "s": int(step)})
                return self._read_shot(step, timeout)
            except HubError as e:
                last_err = e
                time.sleep(0.3)
        raise last_err

    def _read_shot(self, step, timeout):
        w = h = 0
        rows = []
        started = False
        for line in self._lines(timeout):
            if line.startswith("SHOTB"):
                parts = line.split()
                if len(parts) != 3:
                    raise HubError("SHOTB 头不完整: %r" % line)
                w, h = int(parts[1]), int(parts[2])
                if w <= 0 or h <= 0 or w > 560 or h > 170:
                    raise HubError("SHOTB 尺寸异常: %dx%d" % (w, h))
                rows = []
                started = True
                continue
            if line == "SHOTE":
                if not started:
                    raise HubError("先收到 SHOTE")
                if len(rows) != h:
                    raise HubError("行数不足：%d/%d（可能有日志插入或超时）" % (len(rows), h))
                for i, r in enumerate(rows):
                    if len(r) != w * 4:
                        raise HubError("第 %d 行列宽 %d，应为 %d" % (i, len(r), w * 4))
                return self._decode(w, h, rows)
            if started:
                # 截图期间理论上只有 hex 行；其它一律视为插入的日志 → 重试
                if line and not re.fullmatch(r"[0-9A-F]+", line):
                    raise HubError("截图数据里混入日志: %r" % line[:80])
                rows.append(line.strip())
        raise HubError("截图超时（%dx%d, %d 行）" % (w, h, len(rows)))

    @staticmethod
    def _decode(w, h, rows):
        img = Image.new("RGB", (w, h))
        px = img.load()
        for y, r in enumerate(rows):
            for x in range(w):
                v = int(r[x * 4:(x + 1) * 4], 16)
                rr = ((v >> 11) & 0x1F) * 255 // 31
                gg = ((v >> 5) & 0x3F) * 255 // 63
                bb = (v & 0x1F) * 255 // 31
                px[x, y] = (rr, gg, bb)
        return img
