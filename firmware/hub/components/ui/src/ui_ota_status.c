#include "ui_core.h"
#include "ui_widgets.h"
#include "ui_actions.h"
#include "hostlink.h"
#include <stdio.h>

static lv_obj_t *s_ov, *s_title, *s_detail, *s_fill, *s_btn;
static int s_last_status = -1, s_last_prog = -1;

static void build_overlay(void)
{
    s_ov = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_ov);
    lv_obj_set_pos(s_ov, 0, 0);
    lv_obj_set_size(s_ov, UIW_W, UIW_H);
    lv_obj_set_style_bg_color(s_ov, lv_color_hex(0x090B0F), 0);
    lv_obj_set_style_bg_opa(s_ov, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s_ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_ov, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *card = uiw_box_bd(s_ov, 56, 18, 448, 136, C_CARD, C_LINE, 14);
    s_title = uiw_text_c(card, "", 16, 12, 416, 26, &font_12, C_T1);
    s_detail = uiw_text_c(card, "", 16, 40, 416, 22, &font_12, C_T2);
    uiw_box(card, 36, 72, 376, 4, C_LINE, 2);
    s_fill = uiw_box(card, 36, 72, 2, 4, C_GREEN, 2);
    s_btn = uiw_pill_btn(card, 154, 94, 140, 30, "退出升级", 0x243140, 0x3C4B5E, C_T1, ACT_OTA_EXIT);
    lv_obj_add_flag(s_btn, LV_OBJ_FLAG_HIDDEN);
}

void ui_ota_status_tick(void)
{
    const hostlink_state_t *h = hostlink_state();
    int st = h ? h->ota_status : 0;
    int prog = h ? h->ota_progress : 0;
    if (st <= 0) {
        if (s_ov) lv_obj_add_flag(s_ov, LV_OBJ_FLAG_HIDDEN);
        s_last_status = st;
        s_last_prog = prog;
        return;
    }
    if (!s_ov) build_overlay();
    if (st == s_last_status && prog == s_last_prog) return;
    s_last_status = st;
    s_last_prog = prog;
    lv_obj_remove_flag(s_ov, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ov);
    const char *title = "固件升级模式";
    const char *detail = "等待电脑发送升级包…";
    uint32_t col = C_T1;
    switch (st) {
    case 1: title = "固件升级模式"; detail = "等待电脑发送升级包（请保持 USB 连接）"; break;
    case 2: title = "正在升级固件"; detail = "固件接收中，请勿断电…"; break;
    case 3: title = "正在校验固件"; detail = "校验完成后会自动重启…"; break;
    case 4: title = "升级成功"; detail = "固件已写入，设备正在重启…"; col = C_GREEN; break;
    case 5: title = "升级失败"; detail = "已保留当前固件，可重新升级"; col = 0xF0A093; break;
    default: break;
    }
    if (s_btn) {
        if (st == 1 || st == 5) lv_obj_remove_flag(s_btn, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(s_btn, LV_OBJ_FLAG_HIDDEN);
    }
    lv_label_set_text(s_title, title);
    lv_obj_set_style_text_color(s_title, lv_color_hex(col), 0);
    if (st == 2) {
        static char buf[64];
        snprintf(buf, sizeof(buf), "固件接收中，请勿断电… %d%%", prog);
        lv_label_set_text(s_detail, buf);
        int w = 2 + (374 * prog) / 100;
        if (w < 2) w = 2;
        if (w > 376) w = 376;
        lv_obj_set_width(s_fill, w);
        lv_obj_remove_flag(s_fill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_label_set_text(s_detail, detail);
        lv_obj_add_flag(s_fill, LV_OBJ_FLAG_HIDDEN);
    }
}
