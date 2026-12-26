/**
 * @file ui_page_deepseek.c
 * @brief 可选页面：DeepSeek API 余额（数据由上位机查询后随 metrics 带下来）
 *
 * API Key 只保存在上位机本地设置里，固件不保存、不显示 key 原文。
 */
#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "hostlink.h"
#include "dsh_status.h"
#include "ui_status_pill.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *s_amt;
static lv_obj_t *s_sub;
static lv_obj_t *s_hint;
static lv_obj_t *s_page;
static UiStatusPill s_pill;

static void set_label(lv_obj_t *o, const char *txt)
{
    if (!o || !lv_obj_is_valid(o)) return;
    if (strcmp(lv_label_get_text(o), txt) != 0) lv_label_set_text(o, txt);
}

static void deepseek_refresh(void)
{
    if (!s_amt || !lv_obj_is_valid(s_amt)) return;
    const hostlink_state_t *h = hostlink_state();
    bool online = h && hostlink_is_online();

    const char *amount = "--";
    const char *sub = "API 余额";
    const char *status = "API 未连接";
    const char *hint = "等待电脑连接";
    uint32_t status_color = C_T3;
    uint32_t dot_color = C_IDLE;

    if (online && !h->ds_configured) {
        status = "API 未配置";
        hint = "请在电脑端填写 API Key";
        status_color = 0xF0C572;
        dot_color = C_AMBER;
    } else if (online && !h->ds_ok) {
        status = "API 查询失败";
        hint = h->ds_error[0] ? h->ds_error : "请检查 API Key 或网络";
        status_color = 0xF0A093;
        dot_color = C_RED;
    } else if (online) {
        static char amount_buf[32];
        static char sub_buf[24];
        snprintf(amount_buf, sizeof(amount_buf), "%.2f", (double)h->ds_balance);
        snprintf(sub_buf, sizeof(sub_buf), "API 余额");
        amount = amount_buf;
        sub = sub_buf;
        status = "API 可用";
        hint = "";
        status_color = 0x7FD8B4;
        dot_color = C_GREEN;
    }

    set_label(s_amt, amount);
    set_label(s_sub, sub);
    set_label(s_hint, hint);

    /* DSH 状态来自局域网 UDP 心跳，与 DeepSeek 余额相互独立。 */
    dsh_status_snapshot_t st;
    dsh_status_get(&st);
    char dsh_buf[32];
    const char *dsh_text = "DSH 离线";
    uint32_t dsh_color = C_T3;
    uint32_t dsh_dot = C_IDLE;
    bool working = st.online && st.working;
    if (!st.online) {
        dsh_text = "DSH 离线";
    } else if (st.working) {
        if (st.active > 1) {
            snprintf(dsh_buf, sizeof(dsh_buf), "DSH 工作中 %u", (unsigned)st.active);
            dsh_text = dsh_buf;
        } else {
            dsh_text = "DSH 工作中";
        }
        dsh_color = 0xFFC08A;
        dsh_dot = 0xFF8A3D;
    } else {
        dsh_text = "DSH 空闲";
        dsh_color = C_LINK;
        dsh_dot = C_LINK;
    }
    ui_status_pill_update(&s_pill, status, status_color, dot_color,
                          dsh_text, dsh_color, dsh_dot, working);
}

static void deepseek_page_free_cb(lv_event_t *e)
{
    if (lv_event_get_target(e) != s_page) return;
    ui_status_pill_destroy(&s_pill);
    s_page = NULL;
    s_amt = NULL;
    s_sub = NULL;
    s_hint = NULL;
}

lv_obj_t *ui_page_build_deepseek(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_page = s;
    lv_obj_add_event_cb(s, deepseek_page_free_cb, LV_EVENT_DELETE, NULL);
    uiw_box_bd(s, 24, 26, 512, 126, C_CARD, C_LINE, 10);

    /* 左侧暖橙色竖条：与 HUB 的米家强调色一致，但保持深色屏的克制感 */
    uiw_box(s, 40, 44, 4, 88, 0xFF6A00, 2);

    uiw_text(s, "DeepSeek", 60, 40, &fontb_20, C_T1);
    s_sub = uiw_text(s, "API 余额", 60, 70, &font_12, C_T3);
    s_amt = uiw_text(s, "--", 60, 88, &fontb_24, 0x7FD8B4);

    /* 合并状态胶囊：API 状态 | DSH 状态，工作中有思考波浪高亮动画 */
    const UiStatusPillCfg cfg = {
        .x = 300, .y = 50, .w = 220, .h = 34, .radius = 17,
        .bg = 0x20242B, .border = 0x2E3945, .sep = 0x3C4350,
        .work_bg_main = 0x2B1D13, .work_bg_grad = 0x5A321B, .work_border = 0x9B6035,
        .work_highlight = 0xFFFFE3,
    };
    ui_status_pill_create(&s_pill, s, &cfg);
    s_hint = uiw_text(s, "等待电脑连接", 300, 100, &font_12, C_T3);
    lv_obj_set_width(s_hint, 220);
    lv_label_set_long_mode(s_hint, LV_LABEL_LONG_DOT);

    deepseek_refresh();
    return s;
}

void ui_page_deepseek_tick(void)
{
    deepseek_refresh();
}
