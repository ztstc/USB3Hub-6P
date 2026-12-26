/**
 * @file ui_boot.c
 * @brief 开机启动动画：深色极简启动页
 *
 * 设计目标：560×170 横屏上的轻量启动画面。
 *   · 左侧白色圆角卡片 + 6 个端口条，强调这是一台 6 口 HUB
 *   · 右侧 USB HUB / 6-PORT · USB 3.0 / SMART POWER HUB
 *   · 底部暖橙色进度线，一道柔和高光扫过
 *   · 1.5s 后淡出并切回主界面
 *
 * 所有对象只活到动画结束，结束即删除，不常驻内存。
 */

#include "ui_boot.h"
#include "ui_fonts.h"

#include "lvgl.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "boot";

static lv_obj_t *s_scr;
static lv_obj_t *s_main;
static lv_obj_t *s_shine;
static lv_obj_t *s_accent;
static lv_timer_t *s_timer;
static int64_t s_t0;
static bool s_fading;

static void opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void width_cb(void *var, int32_t v)
{
    lv_obj_set_width((lv_obj_t *)var, v);
}

static void x_cb(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static lv_obj_t *label(lv_obj_t *p, const char *txt, int x, int y,
                       const lv_font_t *font, uint32_t col)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    return l;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h,
                     uint32_t bg, uint32_t bd, int radius)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, bd ? 1 : 0, 0);
    if (bd) lv_obj_set_style_border_color(o, lv_color_hex(bd), 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void anim_fade_obj(lv_obj_t *o, uint32_t delay, uint32_t ms, int32_t from, int32_t to)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, ms);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, opa_cb);
    lv_anim_start(&a);
}

static void boot_timer_cb(lv_timer_t *t)
{
    int64_t el = (esp_timer_get_time() - s_t0) / 1000;   /* ms */
    if (!s_fading && el >= 1350) {
        s_fading = true;
        anim_fade_obj(s_scr, 0, 220, LV_OPA_COVER, LV_OPA_TRANSP);
    }
    if (el >= 1600) {
        lv_timer_delete(t);
        s_timer = NULL;
        if (s_main) lv_screen_load(s_main);
        if (s_scr) lv_obj_delete(s_scr);
        s_scr = NULL;
        s_shine = NULL;
        s_accent = NULL;
    }
}

void ui_boot_start(lv_obj_t *main_screen)
{
    if (!main_screen || s_scr) return;
    s_main = main_screen;
    s_t0 = esp_timer_get_time();
    s_fading = false;

    s_scr = lv_obj_create(NULL);
    lv_obj_set_size(s_scr, 560, 170);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(0x0B0D10), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_radius(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_CLICKABLE);
    lv_screen_load(s_scr);

    /* 顶部细线 + 左上角橙色品牌点：米家式的克制点缀 */
    lv_obj_t *brand_dot = box(s_scr, 48, 24, 8, 8, 0xFF6A00, 0, 4);
    lv_obj_set_style_opa(brand_dot, LV_OPA_TRANSP, 0);
    lv_obj_t *brand = label(s_scr, "SMART HOME", 62, 19, &font_12, 0x7C8592);
    lv_obj_set_style_opa(brand, LV_OPA_TRANSP, 0);

    /* ── 左侧 HUB 卡片：6 个端口条 ── */
    lv_obj_t *card = box(s_scr, 44, 38, 86, 86, 0x17191E, 0x2C323B, 22);
    lv_obj_set_style_opa(card, LV_OPA_TRANSP, 0);

    for (int i = 0; i < 6; i++) {
        int col = i % 2;
        int row = i / 2;
        uint32_t c = (i == 1 || i == 4) ? 0xFF6A00 : 0x343B45;
        box(card, 17 + col * 30, 17 + row * 20, 22, 11, c, 0, 5);
    }
    /* 中央状态点：简单、干净，只保留一个品牌点缀 */
    lv_obj_t *core = box(card, 36, 34, 14, 14, 0xFF6A00, 0, 7);
    lv_obj_set_style_bg_opa(core, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(core, 2, 0);
    lv_obj_set_style_border_color(core, lv_color_hex(0xFF6A00), 0);

    lv_obj_t *t1 = label(s_scr, "USB HUB", 158, 43, &fontb_24, 0xFFFFFF);
    lv_obj_t *t2 = label(s_scr, "6-PORT  ·  USB 3.0", 160, 79, &font_12, 0xA7B0BC);
    lv_obj_t *t3 = label(s_scr, "SMART POWER HUB", 160, 97, &font_12, 0x6F7680);
    lv_obj_set_style_opa(t1, LV_OPA_TRANSP, 0);
    lv_obj_set_style_opa(t2, LV_OPA_TRANSP, 0);
    lv_obj_set_style_opa(t3, LV_OPA_TRANSP, 0);

    /* ── 进度线 + 扫描高光 ── */
    lv_obj_t *base = box(s_scr, 160, 124, 240, 3, 0x20242B, 0, 2);
    s_accent = box(s_scr, 160, 124, 0, 3, 0xFF6A00, 0, 2);
    s_shine = box(s_scr, 160, 124, 28, 3, 0xFFC49A, 0, 2);
    lv_obj_set_style_opa(s_shine, LV_OPA_TRANSP, 0);

    lv_obj_t *foot = label(s_scr, "正在启动…", 160, 138, &font_12, 0x8A94A3);
    lv_obj_set_style_opa(foot, LV_OPA_TRANSP, 0);

    /* ── 动画 ── */
    anim_fade_obj(brand_dot, 0, 300, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(brand, 0, 300, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(card, 0, 420, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(core, 160, 260, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(t1, 100, 380, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(t2, 200, 380, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(t3, 280, 380, LV_OPA_TRANSP, LV_OPA_COVER);
    anim_fade_obj(foot, 360, 300, LV_OPA_TRANSP, LV_OPA_COVER);

    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_accent);
        lv_anim_set_values(&a, 0, 240);
        lv_anim_set_time(&a, 700);
        lv_anim_set_delay(&a, 180);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_set_exec_cb(&a, width_cb);
        lv_anim_start(&a);
    }
    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_shine);
        lv_anim_set_values(&a, 160, 372);
        lv_anim_set_time(&a, 800);
        lv_anim_set_delay(&a, 300);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_set_exec_cb(&a, x_cb);
        lv_anim_start(&a);
    }
    anim_fade_obj(s_shine, 320, 120, LV_OPA_TRANSP, LV_OPA_COVER);
    {
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_shine);
        lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_time(&a, 300);
        lv_anim_set_delay(&a, 1050);
        lv_anim_set_exec_cb(&a, opa_cb);
        lv_anim_start(&a);
    }

    s_timer = lv_timer_create(boot_timer_cb, 20, NULL);
    ESP_LOGI(TAG, "boot animation start");
}
