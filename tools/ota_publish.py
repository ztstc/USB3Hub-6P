#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把固件发布到 GitHub 的 OTA 仓库（只存固件，不存源码）。

用法：
    python tools/ota_publish.py --repo-dir ../usbhub-ota --channel hub
    python tools/ota_publish.py --repo-dir ../usbhub-ota --channel demo
    python tools/ota_publish.py --repo-dir ../usbhub-ota --channel both

它会做四件事：
  1. 从 build/ 里找对应的 bin（hub → usbhub.bin，demo → usbhub_demo.bin）
  2. 校验 bin 里的 project_name 与通道匹配（防止拿错文件发布）
  3. 把 bin 复制到 <repo>/<channel>/release/ 下，文件名带版本
  4. 生成该通道的 manifest.json（含 version/url/size/notes/project）

为什么不把发布做成"手动复制 + 手改 JSON"：
   manifest 里的 url、size、project 三个字段任何一个写错，
  设备的表现都是"检查失败：网络或服务器" —— 用户会去查 WiFi，
  根本想不到是发布时少填了一个字节数。
  脚本从 bin 里直接读 project_name 与版本，杜绝这类人工失误。
"""

import argparse
import io
import json
import os
import re
import shutil
import struct
import sys

# 通道 → (bin 文件名, project_name, 相对目录)
CHANNELS = {
    "hub":  {"bin": "usbhub.bin",      "project": "usbhub",      "dir": "hub"},
    "demo": {"bin": "usbhub_demo.bin", "project": "usbhub_demo", "dir": "demo"},
}

# esp_app_desc 在 app 镜像中的偏移（紧跟 24 字节 image header）
# 结构与 IDF 的 esp_app_desc_t 一致：
#   0x20: magic_word(4)  secure_version(4)  reserv1(8)  version(32)  project_name(32)
DESC_OFF        = 0x20
VERSION_OFF     = 0x30
PROJECT_OFF     = 0x50
# esp_app_desc 的 magic 按芯片不同，高位固定 0xABCD：
#   ESP32    0xABCD5432 是 S3 —— 见 IDF esp_app_desc.h。
# 本项目只做 ESP32-S3，所以写死一个值；若将来换芯片，
# 从对应 IDF 版本的 esp_app_desc.h 里抄过来即可。
# （最初我凭印象写成 0xABCDEF12，跑一次就报 magic 不符 —— 值必须查源码。）
APP_DESC_MAGIC  = 0xABCD5432


def read_app_desc(bin_path):
    """从固件镜像里读出 version 与 project_name。

    这两个值在编译时已写进 esp_app_desc，是**唯一可信的**来源 ——
    比从文件名或目录名推断可靠得多（文件名可能是手改的）。
    """
    with io.open(bin_path, "rb") as f:
        head = f.read(DESC_OFF + 0x90)

    if len(head) < DESC_OFF + 0x90:
        raise ValueError("固件太小，读不到 app 描述（%s）" % bin_path)

    magic = struct.unpack("<I", head[DESC_OFF:DESC_OFF + 4])[0]
    if magic != APP_DESC_MAGIC:
        raise ValueError(
            "app 描述 magic 不符（读到 0x%08X，期望 0x%08X）。\n"
            "  可能原因：\n"
            "    ① 传入的是 bootloader / 分区表，而不是应用镜像；\n"
            "    ② 芯片不是 ESP32-S3（magic 按芯片不同，见 esp_app_desc.h）。"
            % (magic, APP_DESC_MAGIC))

    ver  = head[VERSION_OFF:VERSION_OFF + 32].decode("utf-8", "ignore").rstrip("\x00")
    name = head[PROJECT_OFF:PROJECT_OFF + 32].decode("utf-8", "ignore").rstrip("\x00")
    return ver, name


def publish_one(repo_dir, channel, build_dir, notes, base_url):
    cfg = CHANNELS[channel]
    bin_src = os.path.join(build_dir, cfg["bin"])

    if not os.path.isfile(bin_src):
        print("  [跳过] 找不到 %s" % bin_src)
        print("         先构建该通道：%s" % (
            "idf.py build（CONFIG_BSP_BOARD_OSPTEK 未设置）"
            if channel == "hub" else
            "打开 CONFIG_BSP_BOARD_OSPTEK=y 后 idf.py build"))
        return False

    ver, project = read_app_desc(bin_src)

    # ---- 关键校验：bin 的 project_name 必须与通道一致 ----
    if project != cfg["project"]:
        print("  [拒绝] %s 的 project_name 是 %r，而通道 %s 期望 %r"
              % (os.path.basename(bin_src), project, channel, cfg["project"]))
        print("         这是防止拿错文件发布的最后一道检查。")
        print("         如果你刚改了板型，请重新 compile 后再发布。")
        return False

    rel_dir = os.path.join(repo_dir, cfg["dir"], "release")
    os.makedirs(rel_dir, exist_ok=True)

    fname = "%s-%s.bin" % (cfg["project"], ver)
    dst = os.path.join(rel_dir, fname)
    shutil.copy2(bin_src, dst)
    size = os.path.getsize(dst)

    # ---- 生成 manifest ----
    # url 用仓库的 raw 地址形式（不含通道目录，因为 channel 目录已在路径里）
    url = "%s/%s/release/%s" % (base_url.rstrip("/"), cfg["dir"], fname)

    manifest = {
        "version": ver,
        "url":     url,
        "size":    size,
        "notes":   notes or ("%s 通道 %s" % (channel, ver)),
        # project 必须带：固件会用它拦住"刷错通道"的情况
        "project": project,
    }

    mpath = os.path.join(rel_dir, "manifest.json")
    with io.open(mpath, "w", encoding="utf-8", newline="\n") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2)
        f.write("\n")

    print("  %-5s v%-8s %8d B  → %s" % (channel, ver, size, os.path.relpath(dst, repo_dir)))
    print("         manifest: %s" % os.path.relpath(mpath, repo_dir))
    print("         url: %s" % url)
    return True


def main():
    ap = argparse.ArgumentParser(description="发布固件到 GitHub OTA 仓库")
    ap.add_argument("--repo-dir", required=True,
                    help="OTA 仓库目录（只放固件，不放源码）")
    ap.add_argument("--channel", required=True,
                    choices=["hub", "demo", "both"],
                    help="hub=自绘主板正式版 / demo=OSPTEK 演示版 / both=两个都发")
    ap.add_argument("--build-dir", default=None,
                    help="固件构建目录，默认 <项目根>/firmware/hub/build")
    ap.add_argument("--notes", default="",
                    help="更新说明，一行；屏上最多显示约 14 个汉字")
    ap.add_argument("--base-url", default=None,
                    help="下载地址前缀。默认从 --repo-dir 的 git remote 推断")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    build_dir = args.build_dir or os.path.join(root, "firmware", "hub", "build")
    repo_dir = os.path.abspath(args.repo_dir)

    if not os.path.isdir(repo_dir):
        print("仓库目录不存在：%s" % repo_dir)
        print("先建仓库：git init 并推到 GitHub，然后重跑本脚本。")
        return 2

    base_url = args.base_url
    if not base_url:
        base_url = guess_base_url(repo_dir)
        if not base_url:
            print("无法从 git remote 推断下载地址，请用 --base-url 指定。")
            print("形如：https://raw.githubusercontent.com/OWNER/REPO/main")
            return 2

    print("发布到 %s" % repo_dir)
    print("下载前缀 %s" % base_url)
    print("构建目录 %s\n" % build_dir)

    channels = ["hub", "demo"] if args.channel == "both" else [args.channel]
    ok_all = True
    for ch in channels:
        if not publish_one(repo_dir, ch, build_dir, args.notes, base_url):
            ok_all = False

    if not ok_all:
        return 1

    print("\n完成。下一步：")
    print("  cd %s" % repo_dir)
    print("  git add -A && git commit -m \"release %s\"" % (" ".join(channels)))
    print("  git push")
    print("\n设备端生效条件：manifest 里的 version 必须**大于**设备当前版本。")
    print("（固件只认'更新'，不认'降级'；要回退请走 USB 线刷。）")
    return 0


def guess_base_url(repo_dir):
    """从 git remote 推断 raw.githubusercontent.com 地址。"""
    import subprocess
    try:
        url = subprocess.check_output(
            ["git", "-C", repo_dir, "remote", "get-url", "origin"],
            stderr=subprocess.DEVNULL).decode().strip()
    except Exception:
        return None

    # git@github.com:OWNER/REPO.git  →  https://raw.githubusercontent.com/OWNER/REPO/main
    m = re.match(r"git@github\.com:([^/]+)/([^.]+)(?:\.git)?", url)
    if m:
        return "https://raw.githubusercontent.com/%s/%s/main" % (m.group(1), m.group(2))

    m = re.match(r"https://github\.com/([^/]+)/([^.]+?)(?:\.git)?$", url)
    if m:
        return "https://raw.githubusercontent.com/%s/%s/main" % (m.group(1), m.group(2))

    return None


if __name__ == "__main__":
    sys.exit(main())
