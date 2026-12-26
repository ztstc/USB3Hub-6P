#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""一次性补丁：LVGL 模拟器 V12（图片按钮 + lv_arc 进度 + WiFi 配网页）。"""
import io, os, sys

P = os.path.join(os.path.dirname(os.path.abspath(__file__)), "main.c")
s = io.open(P, encoding="utf-8").read()
REP = []

def sub(old, new, tag):
    REP.append((old, new, tag))

# ---------- 头注释 + include + 全局状态 ----------
sub(''' *   子页：lang / wifi / weather / city / portpower / bright / about / update / fault
 *   update 页有 4 种状态：latest / avail / dl / fail
 *   swipe：手机桌面式分页 shell（6 主页面整页平移 + 吸附，状态栏常驻不动）
 */
#include "lvgl.h"''',
''' *   子页：lang / wifi / wifi-scan / wifi-prov / weather / city / portpower / bright / about / update / fault
 *   update 页有 4 种状态：latest / avail / dl / fail
 *   swipe：手机桌面式分页 shell（6 主页面整页平移 + 吸附，状态栏常驻不动）
 *   wake：图片按钮 + lv_arc 长按进度三帧（0% / 50% / 100%）
 */
#include "lvgl.h"
#include "wake_img.h"''',
"头注释/include")

sub("""static lv_obj_t *g_parent;
static int       g_shell_mode;""",
"""static lv_obj_t *g_parent;
static int       g_shell_mode;
static int       g_wake_state;   /* 0 待机 0% / 1 按压 50% / 2 已开机 100% */""",
"全局状态")

# ---------- wake_btn -> 图片按钮 + lv_arc ----------
sub("""/* ---------------- 长按唤醒按钮：3 个候选方案 ---------------- */
/* variant 0 = A 实心圆 + 反白符号
 * variant 1 = B 胶囊 + 文字
 * variant 2 = C 竖条卡片 + 符号 + 文字（填充式） */
/* 长按唤醒键（方案 A：实心琥珀圆 + 反白符号）
 * 待机页与远程开机页共用；on=1 时转绿表示主机已在运行 */
static void wake_btn(lv_obj_t *p, int cx, int cy, int r,
                     const char *main_t, const char *sub, int on)
{
    uint32_t fill = on ? C_GREEN : C_AMBER;
    uint32_t sym  = on ? 0x0C1A14 : 0x1C1408;

    box(p, cx - r, cy - r, 2 * r, 2 * r, fill, r);
    power_glyph(p, cx, cy, r * 14 / 31, sym, 3);

    if (main_t) text_c(p, main_t, cx - r - 14, cy + r + 8, 2 * r + 28, 14, &font_12, C_T2);
    if (sub)    text_c(p, sub,    cx - r - 30, cy + r + 22, 2 * r + 60, 14, &font_12, C_T3);
}""",
"""/* ---------------- 开机按钮：图片按钮 + lv_arc 长按进度 ----------------
 * 之前的折线圆/胶囊都是矢量拼的，观感"很烂"。这里改成：
 *   - 按钮本体：lv_imagebutton（3 张 RGB565 图片，由 make_wake_img.py 生成）
 *   - 长按进度：lv_arc 控件，围绕按钮走 0→100%，松手未满回退、满 100% 触发 WOL
 * 模拟器是静态渲染，用 g_wake_state 渲染 0% / 50% / 100% 三帧；
 * 真机的事件驱动骨架见 docs/UI规格说明.md §5。
 */
static void wake_image_button(lv_obj_t *p, int cx, int cy, int st)
{
    static const lv_image_dsc_t *const imgs[3] = {
        &wake_img_normal, &wake_img_press, &wake_img_on
    };
    uint32_t accent   = (st == 2) ? C_GREEN : C_AMBER;
    int      progress = (st == 2) ? 100 : (st == 1 ? 50 : 0);

    /* 进度环：lv_arc，外径 88，起点旋转到 12 点方向 */
    lv_obj_t *arc = lv_arc_create(p);
    lv_obj_set_size(arc, 88, 88);
    lv_obj_set_pos(arc, cx - 44, cy - 44);
    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_bg_angles(arc, 0, 360);
    lv_arc_set_rotation(arc, 270);
    lv_arc_set_value(arc, progress);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(arc, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x242A31), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(accent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);

    /* 图片按钮：mid/right 传 NULL 表示不做九宫格拉伸，只画一张 72x72 */
    lv_obj_t *btn = lv_imagebutton_create(p);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_RELEASED, imgs[st], NULL, NULL);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_PRESSED,  imgs[st], NULL, NULL);
    lv_obj_set_size(btn, 72, 72);
    lv_obj_set_pos(btn, cx - 36, cy - 36);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
}""",
"wake 图片按钮")

sub("""    wake_btn(s, 507, 88, 31, "长按开机", NULL, 0);
    return s;""",
"""    wake_image_button(s, 507, 88, g_wake_state);
    text_c(s, "长按开机", 447, 134, 120, 14, &font_12, C_T2);
    return s;""",
"待机页调用")

sub("""    /* 右侧唤醒胶囊 */
    wake_btn(s, 470, 78, 34, "长按 1.5 秒开机", NULL, 0);""",
"""    /* 右侧：图片按钮 + lv_arc 进度环 */
    wake_image_button(s, 470, 78, g_wake_state);
    text_c(s, "长按 1.5 秒开机", 410, 126, 120, 14, &font_12, C_T2);""",
"WOL 页调用")

# ---------- WiFi 子页增强 + 两个新页面 ----------
sub("""static lv_obj_t *build_wifi_page(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "WiFi", "usbhub.local", C_T3);

    text(s, "当前网络", 20, 40, &font_12, C_T2);
    wifi(s, 404, 38, 4, C_GREEN, 0x3C424B, 12);
    text_r(s, "USBHub-3F2A", 20, 40, &fontb_12, C_T1);
    hline(s, 20, 58, 520, 0x1E2228);

    row2(s, 64,  "IP",   "192.168.1.42", C_T1, 1, &fontb_12);
    row2(s, 90,  "状态", "已连接 · -52 dBm", 0x7FE0B0, 0, &fontb_12);

    pill_btn(s, 20,  122, 104, 28, "重新配网", 0x1B2733, 0x33566F, 0x9CCBF0);
    pill_btn(s, 132, 122, 104, 28, "忘记网络", 0x241413, C_RED_B,  0xFFB4A6);
    text_r(s, "配网：手机连 USBHub-3F2A 后打开 192.168.4.1", 20, 130, &font_12, C_T3);
    return s;
}""",
"""/* ---------------- 子页：WiFi（配网入口） ---------------- */
static lv_obj_t *build_wifi_page(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "WiFi", "usbhub.local", C_T3);

    text(s, "当前网络", 20, 40, &font_12, C_T2);
    wifi(s, 404, 38, 4, C_GREEN, 0x3C424B, 12);
    text_r(s, "Home-5G", 20, 40, &fontb_12, C_T1);
    hline(s, 20, 58, 520, 0x1E2228);

    row2(s, 64,  "IP",   "192.168.1.42", C_T1, 1, &fontb_12);
    row2(s, 90,  "状态", "已连接 · -58 dBm", 0x7FE0B0, 0, &fontb_12);

    pill_btn(s, 20,  118, 88, 26, "扫描网络", 0x1B2733, 0x33566F, 0x9CCBF0);
    pill_btn(s, 116, 118, 88, 26, "手机配网", 0x16181D, 0x2C3037, 0xCFD3D9);
    pill_btn(s, 212, 118, 88, 26, "忘记网络", 0x241413, C_RED_B,  0xFFB4A6);
    text(s, "选 SSID 在设备屏；密码在手机配网页输入", 20, 148, &font_12, C_T3);
    return s;
}

/* 扫描结果：对应固件 netwifi_scan() 返回的 AP 列表。
 * 设备屏只负责「选 SSID」；密码输入在手机配网页，见 build_wifi_prov()。 */
typedef struct { const char *ssid; int rssi; int lock; } ap_t;
static const ap_t s_aps[3] = {
    { "Home-5G",     -42, 1 },
    { "Office-2.4G", -61, 1 },
    { "CMCC-Guest",  -73, 0 },
};

static lv_obj_t *build_wifi_scan(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "选择网络", "3 个可用", 0x7FE0B0);

    for (int i = 0; i < 3; i++) {
        int y   = 36 + i * 32;
        int sel = (i == 0);
        box_bd(s, 20, y, 520, 29, sel ? 0x17222E : C_CARD,
               sel ? 0x33566F : 0x1E2228, 5);
        text(s, s_aps[i].ssid, 32, y + 5, &font_14, C_T1);
        text(s, s_aps[i].lock ? "WPA2" : "开放", 240, y + 8, &font_12, C_T3);
        int lv = (s_aps[i].rssi > -55) ? 4 : (s_aps[i].rssi > -68) ? 3 : 2;
        wifi(s, 400, y + 8, lv, C_GREEN, 0x3C424B, 12);
        char r[16]; snprintf(r, sizeof(r), "%d dBm", s_aps[i].rssi);
        text_r(s, r, 32, y + 8, &font_12, C_T3);
    }
    pill_btn(s, 20,  136, 88,  26, "返回", 0x16181D, 0x2C3037, 0xCFD3D9);
    pill_btn(s, 116, 136, 150, 26, "下一步：手机输密码", 0x1B2733, 0x33566F, 0x9CCBF0);
    return s;
}

/* SoftAP 配网引导：设备开 AP，手机浏览器在 192.168.4.1 选 SSID + 输密码。
 * 170px 高度 + 44px 触摸热区放不下全键盘，所以密码输入不放在设备屏。 */
static lv_obj_t *build_wifi_prov(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "手机配网", "USBHub-3F2A", C_T3);

    /* 二维码示意（确定性图案，仅用于版式，不是可扫码真实二维码） */
    box(s, 20, 38, 74, 74, 0xFFFFFF, 4);
    for (int y = 0; y < 21; y++) {
        for (int x = 0; x < 21; x++) {
            int corner = (x < 7 && y < 7) || (x > 13 && y < 7) || (x < 7 && y > 13);
            int on;
            if (corner) {
                int lx = x > 13 ? x - 14 : x, ly = y > 13 ? y - 14 : y;
                on = (lx == 0 || lx == 6 || ly == 0 || ly == 6) ||
                     (lx >= 2 && lx <= 4 && ly >= 2 && ly <= 4);
            } else {
                on = ((x * 7 + y * 13 + (x * y) % 5) % 3 == 0);
            }
            if (on) box(s, 23 + x * 3, 41 + y * 3, 3, 3, 0x0B0E12, 0);
        }
    }

    text(s, "1. 连接热点 USBHub-3F2A", 106, 42,  &font_12, C_T2);
    text(s, "2. 打开 192.168.4.1",     106, 64,  &font_12, C_T2);
    text(s, "3. 选择 SSID 并输入密码", 106, 86,  &font_12, C_T2);
    text(s, "等待手机接入…",           106, 110, &font_12, 0xF0C572);

    pill_btn(s, 20,  136, 88,  26, "返回", 0x16181D, 0x2C3037, 0xCFD3D9);
    pill_btn(s, 116, 136, 140, 26, "打开手机配网页", 0x1B2733, 0x33566F, 0x9CCBF0);
    return s;
}""",
"WiFi 页面组")

# ---------- 注册新页面 ----------
sub("""    PAGE("wifi",   build_wifi_page());""",
"""    PAGE("wifi",   build_wifi_page());
    PAGE("wifi-scan", build_wifi_scan());
    PAGE("wifi-prov", build_wifi_prov());""",
"注册新页面")

# ---------- wake 三帧 ----------
sub("""    /* 手机桌面式分页：状态栏常驻，只有内容层整页平移 + 吸附 */
    if (!only || !strcmp(only, "swipe")) {""",
"""    /* 图片按钮 + lv_arc 长按进度：0% / 50% / 100% 三帧 */
    if (!only || !strcmp(only, "wake")) {
        g_wake_state = 0; shot(disp, build_idle(), "wake-0");
        g_wake_state = 1; shot(disp, build_wol(),  "wake-50");
        g_wake_state = 2; shot(disp, build_wol(),  "wake-done");
        g_wake_state = 0;
    }

    /* 手机桌面式分页：状态栏常驻，只有内容层整页平移 + 吸附 */
    if (!only || !strcmp(only, "swipe")) {""",
"wake 三帧")

for old, new, tag in REP:
    n = s.count(old)
    if n != 1:
        print("FAIL [%s] 命中 %d 次" % (tag, n))
        sys.exit(1)
    s = s.replace(old, new, 1)
    print("  ok  %s" % tag)

io.open(P, "w", encoding="utf-8", newline="").write(s)
print("sim/main.c 补丁完成，共 %d 处" % len(REP))
