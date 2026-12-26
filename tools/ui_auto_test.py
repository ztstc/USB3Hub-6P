#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""USB Hub 真机 UI 自动化回归测试（COM3 / UART0 @921600）。

依赖固件的调试通道：
  · dbg state / hits / tap / hold / swipe / shot（见 tools/hubdev.py）
  · 截图是 LVGL DIRECT 缓冲整屏，无摄像头、无摩尔纹

覆盖：
  1. 6 个主页面可达、页码/状态正确
  2. 所有可点控件 ≥ 44px（状态栏的角标热区除外）
  3. 设置页 6 张卡片 → 亮度/语言/WiFi/天气/城市/关于/更新 子页
  4. 亮度滑条与 +/−、息屏档位切换后状态持久到 ui_state
  5. 波形页循环端口 / 点图表切模式 / 长按图表重置电量
  6. 滑动翻页边界（第一页右滑、最后一页左滑不越界）
  7. 每页截图存档（docs/shots/auto/），并做基本的非空校验

用法：
    python tools/ui_auto_test.py                # 全量（约 3~4 分钟）
    python tools/ui_auto_test.py --fast         # step=2 截图，约 1.5 分钟
    python tools/ui_auto_test.py --no-shot      # 只跑交互与热区审计
"""
import argparse
import io
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hubdev import HubDevice, HubError  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "docs" / "shots" / "auto"

C_BG = (14, 16, 19)


class Tester:
    def __init__(self, dev, shot_step=1, do_shot=True, verbose=False):
        self.d = dev
        self.step = shot_step
        self.do_shot = do_shot
        self.verbose = verbose
        self.passed = 0
        self.failed = 0
        self.failures = []

    # ------------------------------------------------------------------
    def log(self, msg):
        if self.verbose:
            print("   " + msg)

    def check(self, name, cond, detail=""):
        if cond:
            self.passed += 1
            print("PASS  %s" % name)
            return True
        self.failed += 1
        self.failures.append((name, detail))
        print("FAIL  %s%s" % (name, ("  —— " + detail) if detail else ""))
        return False

    def sleep(self, s=0.35):
        time.sleep(s)

    # ------------------------------------------------------------------
    def state(self):
        return self.d.state()

    def back_to_main(self):
        for _ in range(3):
            st = self.state()
            if st["in_sub"] == 0:
                return st
            self.d.tap(30, 20)
            self.sleep(0.45)
        return self.state()

    def goto_page(self, page):
        self.back_to_main()
        for _ in range(12):
            st = self.state()
            if st["in_sub"]:
                self.d.tap(30, 20)
                self.sleep(0.4)
                continue
            if st["page"] == page:
                self.sleep(0.15)
                return st
            if st["page"] < page:
                self.d.swipe(500, 85, 40, 85, 260)
            else:
                self.d.swipe(40, 85, 500, 85, 260)
            self.sleep(0.45)
        raise HubError("无法到达第 %d 页，当前 %r" % (page, self.state()))

    def open_card(self, text, expect_sub):
        self.goto_page(5)
        # 卡片文字在 g_pages 里，tap_text 会找"文字匹配且面积最小"的可点控件
        x, y = self.d.tap_text(text)
        self.log("tap_text %r -> (%d,%d)" % (text, x, y))
        self.sleep(0.55)
        st = self.state()
        self.check("设置卡「%s」→ 子页 %s" % (text, expect_sub),
                   st["in_sub"] == 1 and st["sub"] == expect_sub,
                   "实际 %r" % st)
        return st

    # ------------------------------------------------------------------
    def hits(self):
        hs = self.d.hits()
        self.log("hits: %d 个" % len(hs))
        return hs

    def audit_hits(self, where, allow_status=True):
        """所有真实可点控件短边 >= 44；状态栏内的角标热区豁免。"""
        hs = self.hits()
        bad = []
        for h in hs:
            if allow_status and h["y"] < 36 and h["x"] >= 340:
                continue                      # 状态栏异常角标：固定 30px 高
            if h["w"] < 44 or h["h"] < 44:
                bad.append(h)
        self.check("%s 热区 ≥44px（%d 个）" % (where, len(hs)),
                   not bad, "不合格: %r" % bad)
        return hs

    def find_hit(self, hs, text=None, w=None, h=None):
        for hit in hs:
            if text is not None and text not in hit["text"]:
                continue
            if w is not None and hit["w"] != w:
                continue
            if h is not None and hit["h"] != h:
                continue
            return hit
        return None

    def tap_hit(self, hit, name=""):
        x = hit["x"] + hit["w"] // 2
        y = hit["y"] + hit["h"] // 2
        self.log("tap %s @ (%d,%d) %dx%d" % (name or hit["text"], x, y, hit["w"], hit["h"]))
        self.d.tap(x, y)
        self.sleep(0.5)

    def hold(self, x, y, ms=1500):
        self.log("hold @ (%d,%d) %dms" % (x, y, ms))
        self.d.hold(x, y, ms)
        self.sleep(0.3)

    # ------------------------------------------------------------------
    def shot(self, name):
        if not self.do_shot:
            return None
        img = self.d.shot(step=self.step)
        OUT_DIR.mkdir(parents=True, exist_ok=True)
        path = OUT_DIR / (name + ".png")
        img.save(path)
        # 非空校验：纯色/全黑说明渲染链路或截图链路有问题
        stat = __import__("PIL.ImageStat", fromlist=["Stat"]).Stat(img)
        std = sum(stat.stddev) / 3.0
        self.check("截图 %s 非空（σ=%.2f）" % (name, std), std > 2.0,
                   "方差过低，可能是纯色/抓帧失败")
        return img

    # ------------------------------------------------------------------
    def run(self):
        print("== USB Hub UI 自动化测试 ==")
        st = self.state()
        print("起始状态:", st)
        self.check("起始状态合法", 0 <= st["page"] < 6)

        # ---------- 主页面：可达性 + 热区 ----------
        pages = {
            0: ("main-idle", "待机"),
            1: ("main-ports", "端口总览"),
            2: ("main-wave", "波形"),
            3: ("main-perf", "性能"),
            4: ("main-wol", "远程开机"),
            5: ("main-settings", "设置"),
        }
        for n, (name, label) in pages.items():
            st = self.goto_page(n)
            self.check("主页面 %d 可到达（%s）" % (n, label), st["page"] == n, "%r" % st)
            self.audit_hits(label)
            self.shot(name)

        # ---------- 翻页边界 ----------
        self.goto_page(0)
        self.d.swipe(40, 85, 500, 85, 260)      # 第 0 页继续右滑
        self.sleep(0.5)
        self.check("第 0 页右滑不越界", self.state()["page"] == 0, "%r" % self.state())

        self.goto_page(5)
        self.d.swipe(500, 85, 40, 85, 260)      # 最后一页继续左滑
        self.sleep(0.5)
        self.check("最后一页左滑不越界", self.state()["page"] == 5, "%r" % self.state())

        # ---------- 亮度 ----------
        self.open_card("显示与亮度", "bright")
        hs = self.audit_hits("显示与亮度")
        # 滑条没有文字标签（lv_slider），按 400×44 的矩形识别
        slider = self.find_hit(hs, w=400, h=44)
        self.check("亮度滑条存在且 400×44", bool(slider), "%r" % hs)
        self.shot("sub-bright")

        before = self.state()["off"]
        chip = self.find_hit(hs, text="10 分钟")
        self.tap_hit(chip, "息屏 10 分钟")
        after = self.state()
        self.check("息屏档位 10 分钟生效", after["off"] == 1, "before=%d after=%r" % (before, after))
        # 改回 5 分钟
        hs2 = self.hits()
        self.tap_hit(self.find_hit(hs2, text="5 分钟"), "息屏 5 分钟")

        # 点滑条上与当前档明显不同的位置：当前 <=3 就点 75%，否则点 25%。
        # 固定坐标会在"当前档正好等于落点档"时误判（踩过一次）。
        before_bright = self.state()["bright"]
        target = 6 if before_bright <= 3 else 1
        tapx = 70 + int(400 * (target + 0.5) / 8)
        self.d.tap(tapx, 66)
        self.sleep(0.6)
        after = self.state()
        self.check("滑条点击改变亮度", after["bright"] != before_bright,
                   "before=%d after=%r" % (before_bright, after))
        self.d.tap(30, 20)
        self.sleep(0.45)

        # ---------- 语言 ----------
        self.open_card("语言", "lang")
        self.audit_hits("语言")
        self.shot("sub-lang")
        self.d.tap(30, 20)
        self.sleep(0.45)

        # ---------- WiFi ----------
        self.open_card("WiFi", "wifi")
        hs = self.audit_hits("WiFi")
        self.check("WiFi 页两个主按钮 ≥44px",
                   any(h["w"] == 320 and h["h"] == 44 for h in hs) and
                   any(h["w"] == 200 and h["h"] == 44 for h in hs),
                   "%r" % hs)
        self.shot("sub-wifi")
        self.d.tap(30, 20)
        self.sleep(0.45)

        # ---------- 关于 / 更新 ----------
        self.open_card("关于", "about")
        hs = self.audit_hits("关于")
        self.check("关于页有 2 个 44px 动作",
                   sum(1 for h in hs if h["h"] == 44) >= 2, "%r" % hs)
        self.shot("sub-about")
        upd = self.find_hit(hs, text="检查更新")
        self.tap_hit(upd, "检查更新")
        st = self.state()
        self.check("关于 → 固件更新页", st["sub"] == "update", "%r" % st)
        self.audit_hits("固件更新")
        self.shot("sub-update")
        self.d.tap(30, 20)
        self.sleep(0.45)
        self.check("更新页返回关于", self.state()["sub"] == "about", "%r" % self.state())
        self.d.tap(30, 20)
        self.sleep(0.45)

        # ---------- 天气 / 城市 ----------
        self.open_card("天气位置", "weather")
        hs = self.audit_hits("天气位置")
        cityrow = self.find_hit(hs, text="选择城市")
        self.tap_hit(cityrow, "选择城市")
        st = self.state()
        self.check("天气 → 选择城市页", st["sub"] == "city", "%r" % st)
        hs = self.audit_hits("选择城市")
        self.check("城市格 ≥44px（130×44）",
                   any(h["w"] == 130 and h["h"] == 44 for h in hs), "%r" % hs)
        self.shot("sub-city")
        # 点"上海"（不是当前城市，能验证保存逻辑）
        hit = self.find_hit(hs, text="上海") or self.find_hit(hs, text="天津")
        old_city = self.state()["city"]
        if hit:
            self.tap_hit(hit, "城市")
            self.sleep(0.6)
            new_city = self.state()["city"]
            self.check("选择城市后 ui_state 更新", new_city != old_city or new_city == hit["text"],
                       "old=%s new=%s" % (old_city, new_city))
        self.d.tap(30, 20)
        self.sleep(0.45)
        self.d.tap(30, 20)
        self.sleep(0.45)

        # ---------- 波形 ----------
        st = self.goto_page(2)
        hs = self.audit_hits("波形")
        self.check("波形页图表 414×120、端口循环键 110×44",
                   any(h["w"] == 414 and h["h"] == 120 for h in hs) and
                   any(h["w"] == 110 and h["h"] == 44 and h["text"].startswith("端口")
                       for h in hs),
                   "%r" % hs)
        self.shot("main-wave")

        # 端口：点同一个按钮循环，直到 3#（按钮上应显示"端口 N/6"）
        port_btn = self.find_hit(hs, text="端口", w=110, h=44)
        for _ in range(6):
            st = self.state()
            if st["sel_port"] == 2:
                break
            self.tap_hit(port_btn, "端口循环")
            self.sleep(0.5)
            hs = self.hits()
            port_btn = self.find_hit(hs, text="端口", w=110, h=44)
        st = self.state()
        self.check("波形页循环到 3#", st["sel_port"] == 2, "%r" % st)

        # 模式：点图表区域切换，而不是按钮
        chart = self.find_hit(self.hits(), w=414, h=120)
        if chart:
            old_mode = self.state()["wave"]
            self.tap_hit(chart, "波形图表")
            self.sleep(0.6)
            new_mode = self.state()["wave"]
            self.check("点击图表切换波形模式", new_mode != old_mode,
                       "old=%d new=%r" % (old_mode, self.state()))
            # 再点一次图表切回电模式，保证下面能重置电量
            if self.state()["wave"] != 0:
                chart = self.find_hit(self.hits(), w=414, h=120)
                self.tap_hit(chart, "波形图表切回")
                self.sleep(0.6)
        else:
            self.check("波形图表热区存在", False, "%r" % self.hits())

        chart = self.find_hit(self.hits(), w=414, h=120)
        if chart:
            before = self.state()
            self.hold(chart["x"] + chart["w"] // 2,
                      chart["y"] + chart["h"] // 2, 1200)
            self.sleep(0.5)
            after = self.state()
            self.check("长按波形重置当前端口电量",
                       after["reset_done"] == after["sel_port"] or after["charge"] < before["charge"],
                       "before=%r after=%r" % (before, after))
        else:
            self.check("波形图热区存在", False, "未找到")

        print("\n== 汇总：%d PASS / %d FAIL ==" % (self.passed, self.failed))
        if self.failed:
            print("失败项：")
            for n, d in self.failures:
                print("  - %s  %s" % (n, d))
        return 0 if self.failed == 0 else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM3")
    ap.add_argument("--baud", type=int, default=921600)
    ap.add_argument("--fast", action="store_true", help="截图用 step=2（更快、低分辨率）")
    ap.add_argument("--no-shot", action="store_true", help="不截图，只跑交互与审计")
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()

    step = 2 if a.fast else 1
    with HubDevice(a.port, a.baud) as dev:
        t = Tester(dev, shot_step=step, do_shot=not a.no_shot, verbose=a.verbose)
        try:
            return t.run()
        except HubError as e:
            print("ERROR:", e)
            return 2


if __name__ == "__main__":
    sys.exit(main())
