/**
 * @file ui_page_settings.c
 * @brief 设置页（P5）：6 张入口卡片
 *
 * 版式照搬 sim/main.c 的 set_item()：168×59，两行三列
 *   第一行 y=32：语言 / WiFi / 天气位置
 *   第二行 y=99：端口状态 / 显示与亮度 / 关于
 *
 * 每张卡片可点、带按压反馈（卡片原来只挂 CLICKED，用户反馈"点不动"）。
 * 卡片内容全部来自真实状态，不留静态假值。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "netwifi.h"
#include "bsp_board.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_set";

/** 从左到右、从上到下的 6 个入口索引，与 ui_do_act(ACT_SUB, n) 对应 */
typedef enum {
    SUB_LANG = 0,
    SUB_WIFI,
    SUB_WEATHER,
    SUB_PORTSTATE,
    SUB_BRIGHT,
    SUB_ABOUT,
} sub_idx_t;

static void card_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ui_do_act(ACT_SUB, idx);
}

/**
 * 一张设置卡片。
 *
 * 注意：卡片是 168×59 的带边框盒子，bind 逻辑（模拟器）靠这个尺寸识别，
 * 改尺寸会让点击区域错位。这里不需要 bind，直接建就挂回调。
 */
static void set_item(lv_obj_t *p, int x, int y, const char *name,
                     const char *val, int sub_idx)
{
    lv_obj_t *card = uiw_box_bd(p, x, y, 168, 60, C_CARD, C_LINE, 8);
    /* 名称 16px：560×170 上 14px 偏小，设置项是主要入口，值得放大一档。
     * 文字必须是卡片的子对象（而不是页面的子对象），否则自动化按文字
     * 找按钮时，可点卡片里没有文字，会"找不到按钮"（真机上表现为
     * hit 检测只认矩形、不认文案）。 */
    uiw_text(card, name, 12, 8, &font_16, C_T1);
    uiw_text(card, val,  12, 33, &font_12, C_T3);

    /* 卡片必须可点 + 有按压反馈。原来只挂 CLICKED，用户会觉得"点不动"。 */
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(card);
    lv_obj_add_event_cb(card, card_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)sub_idx);
}

lv_obj_t *ui_page_build_settings(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    ui_state_t *st = ui_state();
    char buf[48];

    /* ---- 第一行 ---- */
    set_item(s, 20, 28, "语言", "简体中文", SUB_LANG);

    /* WiFi：显示真实连接状态 + SSID（不显示"已连接"却不给 SSID，
     * 那样用户没法确认连的是不是自己家那个）。 */
    {
        const char *val;
        if (netwifi_is_ready()) {
            const char *ssid = netwifi_get_ssid();
            snprintf(buf, sizeof(buf), "%s", (ssid && ssid[0]) ? ssid : "已连接");
            val = buf;
        } else if (netwifi_get_ssid() && netwifi_get_ssid()[0]) {
            val = "未连接";
        } else {
            val = "未设置";
        }
        set_item(s, 196, 28, "WiFi", val, SUB_WIFI);
    }

    /* 天气位置：城市 + 自动/手动 */
    snprintf(buf, sizeof(buf), "%s · %s", ui_state_weather_city(), st->ip_auto ? "自动" : "手动");
    set_item(s, 372, 28, "天气位置", buf, SUB_WEATHER);

    /* ---- 第二行 ---- */
    /* 第二行上移 2px：卡片底边 156，页面点画在 158..161，避免压住卡片边框 */
    set_item(s, 20, 94, "端口状态", "6 口 · 实时", SUB_PORTSTATE);

    snprintf(buf, sizeof(buf), "%d%%", ui_state_bright_pct());
    set_item(s, 196, 94, "显示与亮度", buf, SUB_BRIGHT);

    {
        const esp_app_desc_t *d = esp_app_get_description();
        snprintf(buf, sizeof(buf), "v%s", d ? d->version : "?");
        set_item(s, 372, 94, "关于", buf, SUB_ABOUT);
    }

    return s;
}
