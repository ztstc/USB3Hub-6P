/**
 * @file ui_page_whale.c
 * @brief 可选主页面：DeepSeek 余额 · 鲸鱼版
 *
 * 参考 MeteorNOX/DeepSeek-Balance-Whale-Widget 的余额气泡和按压手感：
 *   · 黑色整页背景 + 右下角 180×170 角色图（保留 DSniang1.png）
 *   · 6 张预生成的 RGB565 图片，按 GitHub 的
 *     scaleY(0.88) scaleX(1.05) -> 过冲 -> 回弹 -> 稳定 逐帧播放。
 *     完全不做运行时缩放/解码，CPU/PSRAM 开销很低。
 *   · 靛蓝余额气泡：DeepSeek / ￥ 70.96 / 总余额 / 状态。
 *   · 点一下鲸鱼发送 refresh_balance，只请求刷新余额。
 */
#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "hostlink.h"
#include "dsh_status.h"
#include "ui_status_pill.h"
#include "whale_img.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_whale";
static lv_obj_t *s_whale;
static lv_obj_t *s_whale_page;
static lv_obj_t *s_amt;
static lv_obj_t *s_currency;
static lv_obj_t *s_sub;
static UiStatusPill s_pill;
static lv_timer_t *s_whale_tmr;
static bool s_releasing;
static bool s_pressed;
static int s_anim_i;

static const lv_image_dsc_t *const k_press_seq[] = {
    &whale_img_press1, &whale_img_squish,
};
static const lv_image_dsc_t *const k_release_seq[] = {
    &whale_img_squish, &whale_img_overshoot, &whale_img_rebound,
    &whale_img_settle, &whale_img_normal,
};

static void set_label(lv_obj_t *o, const char *txt)
{
    if (!o || !lv_obj_is_valid(o)) return;
    if (strcmp(lv_label_get_text(o), txt) != 0) lv_label_set_text(o, txt);
}

static void whale_set_image(const lv_image_dsc_t *img)
{
    if (s_whale && lv_obj_is_valid(s_whale)) lv_image_set_src(s_whale, img);
}

static void whale_stop_timer(void)
{
    if (s_whale_tmr) {
        lv_timer_delete(s_whale_tmr);
        s_whale_tmr = NULL;
    }
}

static void whale_anim_cb(lv_timer_t *t)
{
    if (!s_whale || !lv_obj_is_valid(s_whale)) {
        whale_stop_timer();
        return;
    }
    if (s_releasing) {
        if (s_anim_i < (int)(sizeof(k_release_seq) / sizeof(k_release_seq[0]))) {
            whale_set_image(k_release_seq[s_anim_i++]);
        }
        if (s_anim_i >= (int)(sizeof(k_release_seq) / sizeof(k_release_seq[0]))) {
            lv_timer_delete(t);
            s_whale_tmr = NULL;
        }
    } else {
        if (s_anim_i < (int)(sizeof(k_press_seq) / sizeof(k_press_seq[0]))) {
            whale_set_image(k_press_seq[s_anim_i++]);
        }
        if (s_anim_i >= (int)(sizeof(k_press_seq) / sizeof(k_press_seq[0]))) {
            lv_timer_delete(t);
            s_whale_tmr = NULL;   /* 按住：停在最扁的一帧 */
        }
    }
}

static void whale_start_anim(bool releasing)
{
    whale_stop_timer();
    s_releasing = releasing;
    s_anim_i = 0;
    if (releasing) whale_set_image(&whale_img_squish);
    s_whale_tmr = lv_timer_create(whale_anim_cb, releasing ? 45 : 65, NULL);
}

static void whale_pressed_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    s_pressed = true;
    whale_start_anim(false);
}

static void whale_released_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    if (!s_pressed) return;
    s_pressed = false;
    whale_start_anim(true);
}

static void whale_press_lost_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    s_pressed = false;
    whale_stop_timer();
    whale_set_image(&whale_img_normal);
}

static void whale_clicked_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    hostlink_send_cmd("refresh_balance", 0, NULL, 0);
}

static void whale_page_free_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_whale_page) return;
    whale_stop_timer();
    ui_status_pill_destroy(&s_pill);
    s_whale = NULL;
    s_whale_page = NULL;
    s_amt = NULL;
    s_currency = NULL;
    s_sub = NULL;
}

static void whale_refresh(void)
{
    if (!s_amt || !lv_obj_is_valid(s_amt)) return;
    const hostlink_state_t *h = hostlink_state();
    bool online = h && hostlink_is_online();
    const char *amount = "--";
    const char *coin = "￥";
    const char *sub = "总余额";
    const char *status = "未连接";
    uint32_t status_color = 0xB9C7F2;
    uint32_t dot_color = C_IDLE;

    if (online && !h->ds_configured) {
        status = "未配置"; sub = "请在电脑端填写 API Key";
        status_color = 0xF0C572; dot_color = C_AMBER;
    } else if (online && !h->ds_ok) {
        status = "查询失败";
        sub = h->ds_error[0] ? h->ds_error : "请检查 API Key 或网络";
        status_color = 0xF0A093; dot_color = C_RED;
    } else if (online) {
        static char amount_buf[32], sub_buf[32];
        snprintf(amount_buf, sizeof(amount_buf), "%.2f", (double)h->ds_balance);
        const char *cur = h->ds_currency[0] ? h->ds_currency : "CNY";
        coin = (strcmp(cur, "USD") == 0) ? "$" : (strcmp(cur, "CNY") == 0 ? "￥" : cur);
        snprintf(sub_buf, sizeof(sub_buf), "总余额");
        amount = amount_buf; sub = sub_buf;
        status = "可用";
        status_color = 0xC8F5DF; dot_color = C_GREEN;
    }

    set_label(s_amt, amount);
    set_label(s_currency, coin);
    set_label(s_sub, sub);
    dsh_status_snapshot_t st;
    dsh_status_get(&st);
    char dsh_buf[32];
    const char *dsh_text = "DSH离线";
    uint32_t dsh_color = 0x7F8BB2;
    uint32_t dsh_dot = C_IDLE;
    bool working = st.online && st.working;
    if (!st.online) {
        dsh_text = "DSH离线";
    } else if (st.working) {
        if (st.active > 1) {
            snprintf(dsh_buf, sizeof(dsh_buf), "DSH工作中%u", (unsigned)st.active);
            dsh_text = dsh_buf;
        } else {
            dsh_text = "DSH工作中";
        }
        dsh_color = 0xFFC08A;
        dsh_dot = 0xFF9B54;
    } else {
        dsh_text = "DSH空闲";
        dsh_color = 0xB9C7F2;
        dsh_dot = 0x8BBDF0;
    }
    ui_status_pill_update(&s_pill, status, status_color, dot_color,
                          dsh_text, dsh_color, dsh_dot, working);
}

lv_obj_t *ui_page_build_whale(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_whale_page = s;
    s_whale_tmr = NULL;
    s_pressed = false;
    s_releasing = false;
    lv_obj_add_event_cb(s, whale_page_free_cb, LV_EVENT_DELETE, NULL);

    /* GitHub 默认余额气泡的靛蓝卡片：DeepSeek / 大号余额 / 总余额 / 状态 */
    uiw_box_bd(s, 24, 28, 336, 122, 0x1B2A6B, 0x3A56A8, 22);
    uiw_text(s, "DeepSeek", 48, 42, &font_16, 0xEEF2FF);

    /* 单个合并胶囊：左侧 API 可用/未配置/查询失败，右侧 DSH 空闲/工作中/离线。
     * 宽度给足 170px，避免与标题或鲸鱼图重叠；DSH 工作中做思考波浪高亮。 */
    const UiStatusPillCfg cfg = {
        .x = 174, .y = 39, .w = 170, .h = 30, .radius = 15,
        .bg = 0x141F55, .border = 0x3955A4, .sep = 0x2D448E,
        .work_bg_main = 0x182458, .work_bg_grad = 0x53314A, .work_border = 0x93602F,
        .work_highlight = 0xFFF4DC,
    };
    ui_status_pill_create(&s_pill, s, &cfg);

    s_currency = uiw_text(s, "￥", 50, 95, &font_16, 0xF4C96B);
    s_amt = uiw_text(s, "--", 78, 78, &font_34, 0xFFFFFF);
    s_sub = uiw_text(s, "总余额", 50, 124, &font_12, 0xB9C7F2);
    /* 查询失败的详细文案可能很长；限定在 DSH 胶囊左侧并用省略号收尾，
     * 避免长错误文本被胶囊覆盖。 */
    lv_obj_set_width(s_sub, 170);
    lv_label_set_long_mode(s_sub, LV_LABEL_LONG_DOT);

    /* 180×170 黑底预压缩帧，右下角与屏幕完全对齐；页码点在屏幕中下，不会压住它。 */
    s_whale = lv_image_create(s);
    lv_image_set_src(s_whale, &whale_img_normal);
    lv_obj_set_pos(s_whale, 380, 0);
    lv_obj_remove_flag(s_whale, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_whale, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_whale, whale_pressed_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(s_whale, whale_released_cb, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(s_whale, whale_press_lost_cb, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(s_whale, whale_clicked_cb, LV_EVENT_CLICKED, NULL);

    whale_refresh();
    return s;
}

void ui_page_whale_tick(void)
{
    whale_refresh();
}
