#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
恢复 OSPTEK demo 板的原厂固件。

用法：
    python tools/ota_restore_factory.py --port COM3
    python tools/ota_restore_factory.py --port COM3 --full      # 整片 16MB 恢复
    python tools/ota_restore_factory.py --port COM3 --dry-run   # 只显示将执行什么

────────────────────────────────────────────────────────────
为什么这个脚本必须存在
────────────────────────────────────────────────────────────
原厂分区表与我们的**完全不同**：

    原厂                        我们的
    nvs       0x9000  24KB      nvs       0x9000  24KB
    phy_init  0xF000   4KB      otadata   0xF000   8KB   ← 位置冲突
    factory   0x10000  6MB      phy_init  0x11000  4KB   ← 位置冲突
                                ota_0     0x20000  4MB
                                ota_1     0x420000 4MB

烧录我们的固件会覆盖原厂 bootloader、分区表、phy_init。
一旦烧下去，原厂固件在 flash 上就不存在了 —— 只能靠这份备份恢复。
所以备份不是"以防万一"，而是"唯一退路"。

────────────────────────────────────────────────────────────
两种恢复方式怎么选
────────────────────────────────────────────────────────────
--full（整片 16MB）
    最彻底：按字节还原整个 flash，包括空白区。
    优点：结果与出厂状态**完全一致**，不会有残留分区。
    缺点：要写 16MB，约 3~4 分钟。

分段（默认）
    只写有内容的区域（bootloader / 分区表 / 应用，共约 720KB）。
    优点：快（约 15 秒）。
    风险：**残留**。我们的分区表用了 0x420000 之后的区域，
    原厂分区表里那段是空闲的。分段写回后，原厂固件能正常启动
    （因为它只看 0x10000 的 factory），但那 8MB 里还是我们留下的垃圾。
    如果你之后要拿这块板做别的事，残留数据可能造成困惑。

结论：**只要不是赶时间，用 --full。**
"""

import argparse
import hashlib
import io
import os
import subprocess
import sys

# 原厂分段烧录表：文件名 → (偏移, 说明)
SEGMENTS = [
    ("bootloader.bin",      0x0,     "bootloader（含 0x0 起的二级引导）"),
    ("partition-table.bin", 0x8000,  "分区表"),
    ("app-nvs.bin",         0x9000,  "NVS（原厂 WiFi 校准等）"),
    ("phy_init.bin",        0xF000,  "phy_init（射频校准）"),
    ("factory-app.bin",     0x10000, "factory 应用固件"),
]

FULL_BIN   = "full-16MB.bin"
BACKUP_DIR = os.path.join("backup", "demo-factory")


def sha256_file(path):
    h = hashlib.sha256()
    with io.open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description="恢复 demo 板原厂固件")
    ap.add_argument("--port", required=True, help="串口，如 COM3")
    ap.add_argument("--baud", default="921600", help="烧录速率，默认 921600")
    ap.add_argument("--full", action="store_true",
                    help="整片 16MB 恢复（推荐：无残留，但要 3~4 分钟）")
    ap.add_argument("--dry-run", action="store_true", help="只打印将执行的命令")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    bdir = os.path.join(root, BACKUP_DIR)

    if not os.path.isdir(bdir):
        print("找不到备份目录：%s" % bdir)
        return 2

    print("=== demo 板原厂固件恢复 ===")
    print("备份目录 %s\n" % bdir)

    # ---- 先校验备份文件本身 ----
    if args.full:
        full = os.path.join(bdir, FULL_BIN)
        if not os.path.isfile(full):
            print("找不到整片备份：%s" % full)
            return 2
        size = os.path.getsize(full)
        if size != 16 * 1024 * 1024:
            print("整片备份大小不对：%d（应为 16777216）" % size)
            return 2
        print("整片备份  %d B  sha256=%s" % (size, sha256_file(full)[:24]))

        cmd = ["esptool", "--chip", "esp32s3", "-p", args.port,
               "-b", args.baud, "write-flash", "0x0", full]
    else:
        # 分段模式：逐项确认存在
        files = []
        for name, off, desc in SEGMENTS:
            p = os.path.join(bdir, name)
            if not os.path.isfile(p):
                print("缺少分段文件：%s（%s）" % (p, desc))
                return 2
            files.append((p, off, name))
            print("  %-24s 0x%06X  %8d B" % (name, off, os.path.getsize(p)))

        print("\n⚠ 分段恢复会留下我们固件的残留数据（0x420000 之后）。")
        print("  仅当赶时间时使用；建议改用 --full。\n")

        cmd = ["esptool", "--chip", "esp32s3", "-p", args.port,
               "-b", args.baud, "write-flash"]
        for p, off, _ in files:
            cmd += ["0x%X" % off, p]

    print("\n将执行：")
    print("  " + " ".join(cmd))

    if args.dry_run:
        print("\n(--dry-run，未实际写入)")
        return 0

    print("\n开始烧录，请勿断开 USB …\n")
    # 用 subprocess 直接继承 stdout，这样进度条能实时显示
    r = subprocess.run(cmd, cwd=root)
    if r.returncode != 0:
        print("\n烧录失败（退出码 %d）" % r.returncode)
        return r.returncode

    print("\n恢复完成。拔插一次 USB，设备应回到出厂状态。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
