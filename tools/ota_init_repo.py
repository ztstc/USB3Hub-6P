#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
初始化一个「只存固件」的 GitHub OTA 仓库。

用法：
    python tools/ota_init_repo.py --dir ../usbhub-ota
    python tools/ota_init_repo.py --dir ../usbhub-ota --remote git@github.com:you/usbhub-ota.git

它建好这些：
    <dir>/.gitignore          忽略无关文件，只留 bin / json / README
    <dir>/README.md           仓库说明（从 docs/OTA仓库模板-README.md 拷贝）
    <dir>/hub/release/        正式版通道
    <dir>/demo/release/       演示版通道
    <dir>/hub/release/.gitkeep
    <dir>/demo/release/.gitkeep
    （可选）git init + 配 remote + 首次提交

为什么不让人手动 mkdir：
  少了 .gitkeep 会导致空目录不被 git 跟踪，第一次发布时目录"莫名其妙不存在"；
  少了 .gitignore 又容易把 build 产物、临时文件一起推上去。
"""

import argparse
import io
import os
import shutil
import subprocess
import sys

GITIGNORE = """\
# 只保留固件与清单，其余一律忽略 —— 这是个"纯发布仓库"。
*
!README.md
!.gitignore
!**/
!**/release/
!**/*.bin
!**/manifest.json
# .gitkeep 要保留：没有它，空目录 clone 后不存在，
# 第一次发布时脚本会因目录缺失而失败（而且报错信息不会指向这里）。
!**/.gitkeep

# 明确排除这些常见垃圾（即使上面写了 !**/*.bin 也不会误收）
**/build/
**/.DS_Store
**/Thumbs.db
"""


def write_if_absent(path, content):
    if os.path.exists(path):
        print("  跳过（已存在）%s" % os.path.relpath(path))
        return
    with io.open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)
    print("  写入 %s" % os.path.relpath(path))


def main():
    ap = argparse.ArgumentParser(description="初始化只存固件的 OTA 仓库")
    ap.add_argument("--dir", required=True, help="仓库目录（不存在会自动创建）")
    ap.add_argument("--remote", default=None,
                    help="可选：git remote 地址。给了就顺便 git init + 首次提交")
    args = ap.parse_args()

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    repo = os.path.abspath(args.dir)

    print("初始化 OTA 仓库：%s\n" % repo)

    # ---- 目录 ----
    for ch in ("hub", "demo"):
        d = os.path.join(repo, ch, "release")
        os.makedirs(d, exist_ok=True)
        print("  目录 %s" % os.path.relpath(d, repo))
        # .gitkeep 让空目录能被 git 跟踪
        write_if_absent(os.path.join(d, ".gitkeep"), "")

    # ---- .gitignore ----
    write_if_absent(os.path.join(repo, ".gitignore"), GITIGNORE)

    # ---- README ----
    tpl = os.path.join(root, "docs", "OTA仓库模板-README.md")
    dst = os.path.join(repo, "README.md")
    if os.path.exists(tpl) and not os.path.exists(dst):
        shutil.copy2(tpl, dst)
        print("  写入 README.md（来自 docs/OTA仓库模板-README.md）")
    else:
        print("  跳过 README.md")

    # ---- git ----
    if args.remote:
        if not os.path.isdir(os.path.join(repo, ".git")):
            run(["git", "init", "-b", "main"], repo)
        run(["git", "add", "-A"], repo)
        run(["git", "-c", "user.email=ota@local", "-c", "user.name=ota",
             "commit", "-m", "init: OTA firmware repo"], repo, allow_fail=True)
        r = run(["git", "remote", "add", "origin", args.remote], repo, allow_fail=True)
        if r != 0:
            run(["git", "remote", "set-url", "origin", args.remote], repo)

        print("\n已配置 remote。下一步手动执行（首次推送要确认权限）：")
        print("  cd %s" % repo)
        print("  git push -u origin main")
        print("\n推到 GitHub 后，用 --base-url 或让脚本自动推断下载地址，")
        print("再把该地址写进固件的 CONFIG_OTA_MANIFEST_URL。")

    print("\n完成。")
    return 0


def run(cmd, cwd, allow_fail=False):
    """跑一条命令并回显。返回退出码（allow_fail 时不中断）。"""
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    except FileNotFoundError:
        print("  [警告] 找不到命令：%s" % cmd[0])
        return 127
    if p.returncode != 0 and not allow_fail:
        print("  [失败] %s\n%s" % (" ".join(cmd), p.stderr.strip()))
        sys.exit(p.returncode)
    print("  $ %s" % " ".join(cmd))
    return p.returncode


if __name__ == "__main__":
    sys.exit(main())
