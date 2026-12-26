"""读 COM 口一段启动日志，用于烧录后验证。"""
import sys
import time

try:
    import serial
except ImportError:
    print("缺少 pyserial：pip install pyserial")
    sys.exit(2)

PORT = sys.argv[1] if len(sys.argv) > 1 else 'COM3'
SECS = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0

ser = serial.Serial(PORT, 115200, timeout=1)
# 用 RTS 拉一下复位（ESP32 的 EN 脚接 RTS）
ser.setDTR(False)
ser.setRTS(True)
time.sleep(0.1)
ser.setRTS(False)
time.sleep(0.2)

buf = b""
end = time.time() + SECS
while time.time() < end:
    buf += ser.read(4096)
ser.close()

text = buf.decode("utf-8", "ignore")
lines = [l.rstrip() for l in text.splitlines() if l.strip()]

# 去掉 ANSI 颜色
import re
ansi = re.compile(r"\x1b\[[0-9;]*m")

KEY = ("bsp", "ui", "shell", "ota", "demo", "Project", "ELF", "boot",
       "rst:", "I (", "W (", "E (", "I ", "W ", "E ")

found = []
for l in lines:
    l = ansi.sub("", l)
    if any(k in l for k in KEY):
        found.append(l)

print("=== 启动日志（%s, %.0fs）===" % (PORT, SECS))
for l in found[:60]:
    print(l[:170])
if not found:
    print("(没有匹配到关键行，原始前 20 行：)")
    for l in lines[:20]:
        print(ansi.sub("", l)[:170])
