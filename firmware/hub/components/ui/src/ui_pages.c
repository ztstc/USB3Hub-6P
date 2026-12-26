/**
 * @file ui_pages.c
 * @brief 页面入口：决定开机后建哪一页
 *
 * 正常固件直接进端口总览页（这台 Hub 的主页）。
 * 把 UI_SHOW_SELFTEST 改成 1 则停在"接入自检页"，用于上板排障：
 * 真机"屏幕黑着"可能是六七种原因（QSPI 没起、panel 没 reset、背光没开、
 * flush 回调没接、LVGL 没跑、缓冲申请失败、屏方向不对），
 * 自检页把能确认的东西一次显示出来，出问题一眼定位到哪一层。
 */

#include "ui_core.h"
#include "ui_pages.h"
#include "ui_indev.h"
#include "ui_shell.h"

#include "bsp_display.h"
#include "bsp_touch.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <stdbool.h>

static const char *TAG = "ui_pages";

/* 改成 1 就停在自检页（仅上板排障时用） */
#ifndef UI_SHOW_SELFTEST
#define UI_SHOW_SELFTEST 0
#endif

#if UI_SHOW_SELFTEST

/* ---- 以下只在自检模式下编译 ---- */
#define C_BG     0x000000
#define C_CARD   0x17191E
#define C_LINE   0x262A31
#define C_T1     0xECEEF1
#define C_T2     0xA7AEB8
#define C_T3     0x8B929C
#define C_GREEN  0x3ECF8E

static lv_obj_t *s_line_tick;
static lv_obj_t *s_line_touch;
static uint32_t  s_frames;
static bool      s_touch_hit;   /* 已经点过屏幕：之后不再覆盖坐标显示 */

static void selfcheck_timer_cb(lv_timer_t *t)
{
    (void)t;
    char buf[64];
    snprintf(buf, sizeof(buf), "tick %u s   frames %u",
             (unsigned)(esp_timer_get_time() / 1000000), (unsigned)s_frames);
    if (s_line_tick) lv_label_set_text(s_line_tick, buf);

    if (s_line_touch && !s_touch_hit) {
        lv_label_set_text(s_line_touch,
                          bsp_touch_ready() ? "touch: ready, tap anywhere"
                                            : "touch: NOT ready");
    }
}

static void on_pressed(lv_event_t *e)
{
    (void)e;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t pt;
    lv_indev_get_point(ind, &pt);

    char buf[48];
    snprintf(buf, sizeof(buf), "touch: x=%d y=%d", (int)pt.x, (int)pt.y);
    if (s_line_touch) lv_label_set_text(s_line_touch, buf);
    s_touch_hit = true;
}

static void render_start_cb(lv_event_t *e)
{
    (void)e;
    s_frames++;
}

static lv_obj_t *mk_label(lv_obj_t *parent, const char *txt, int y, uint32_t color)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, txt);
    /* 自检页刻意用英文 + LVGL 内置字体：这一页的目的是验证链路，
     * 不该因为中文点阵没搬好而卡住。中文界面在 ports 页里验证。 */
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, 16, y);
    return l;
}

static void ui_selftest_build(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_display_add_event_cb(lv_display_get_default(), render_start_cb,
                            LV_EVENT_RENDER_START, NULL);
    lv_obj_add_flag(scr, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(scr, on_pressed, LV_EVENT_PRESSED, NULL);

    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_pos(card, 8, 8);
    lv_obj_set_size(card, 544, 154);
    lv_obj_set_style_bg_color(card, lv_color_hex(C_CARD), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 8, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    char buf[96];
    const esp_app_desc_t *desc = esp_app_get_description();

    mk_label(card, "UI self-test: link OK", 10, C_T1);

    snprintf(buf, sizeof(buf), "Screen %d x %d    LVGL %d.%d.%d",
             UI_H_RES, UI_V_RES,
             LVGL_VERSION_MAJOR, LVGL_VERSION_MINOR, LVGL_VERSION_PATCH);
    mk_label(card, buf, 34, C_T2);

    snprintf(buf, sizeof(buf), "Firmware %s", desc->version);
    mk_label(card, buf, 56, C_T2);

    s_line_tick  = mk_label(card, "tick ...", 80, C_GREEN);
    s_line_touch = mk_label(card, "touch: ...", 102, C_T2);
    mk_label(card, "numbers moving = LVGL running / tap = touch OK", 126, C_T3);

    lv_timer_create(selfcheck_timer_cb, 500, NULL);
    ESP_LOGI(TAG, "self-test page built");
}

#endif  /* UI_SHOW_SELFTEST */

/* ---------------- 页面注册表 ----------------
 * 返回 NULL 表示该页尚未实现：shell 会跳过它并打 WARN，
 * 而不是崩机 —— 这样"实现一半"也能上板看效果。 */
ui_page_root_fn_t ui_pages_builder(ui_page_t page)
{
    switch (page) {
    case UI_PG_IDLE:     return ui_page_build_idle;
    case UI_PG_PORTS:    return ui_page_build_ports;
    case UI_PG_WAVE:     return ui_page_build_wave;
    case UI_PG_PERF:     return ui_page_build_perf;
    case UI_PG_WOL:      return ui_page_build_wol;
    case UI_PG_SETTINGS: return ui_page_build_settings;
    case UI_PG_DEEPSEEK: return ui_page_build_deepseek;
    case UI_PG_CALENDAR: return ui_page_build_calendar;
    case UI_PG_WHALE:    return ui_page_build_whale;
    case UI_PG_MUSIC:    return ui_page_build_music;
    case UI_PG_SPECTRUM: return ui_page_build_spectrum;
    default:             return NULL;
    }
}

void ui_pages_init(void)
{
#if UI_SHOW_SELFTEST
    ui_selftest_build();
#else
    /* 建立完整 6 页界面（滑动翻页 + 常驻状态栏 + 页码点） */
    ui_shell_build();
#endif
}
