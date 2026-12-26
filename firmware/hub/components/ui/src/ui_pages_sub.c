/**
 * @file ui_pages_sub.c
 * @brief 简单子页集合：语言 / 显示亮度 / 端口状态 / 关于 / 异常提示
 *
 * 为什么合成一个文件：
 *   这些页面各自只有十几行绘制代码，拆成 5 个文件会让目录难读。
 *   复杂子页（WiFi / 天气 / 城市 / 更新）另有文件。
 *
 * 全部照搬 sim/main.c 的版式，数据换成真实来源。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "bsp_board.h"
#include "bsp_monitor.h"
#include "bsp_display.h"
#include "esp_app_desc.h"
#include "ota.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *ui_page_build_calib_confirm(void);
static void calib_entry_open_cb(lv_event_t *e);
static lv_obj_t *s_calib_status;
static lv_obj_t *s_calib_start;
static lv_obj_t *s_ps_detail[6];
static lv_obj_t *s_ps_state[6];

/* ============================================================
 * 语言
 * ============================================================ */
lv_obj_t *ui_page_build_lang(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    uiw_chrome(s, "语言", "简体中文", C_T3);

    /* 语言选项做成 532×44 的整行，而不是 104×30 的小按钮 ——
     * 560×170 的屏上，30px 高的按钮戴手套/单手都很难点中。
     * 当前语言仍不接点击（点它没有意义），但保留整行视觉。 */
    lv_obj_t *zh = uiw_box_bd(s, 14, 44, 532, 44, 0x12211A, 0x2B5C46, 8);
    uiw_text(zh, "简体中文", 16, 12, &font_14, C_T1);
    /* 不要用 ✓：U+2713 不在 12px 字库里，屏上会变成方框（截图已证实）。
     * 选中态已经有绿框 + 绿字，不需要再加符号。 */
    uiw_text_r(zh, "当前", 16, 14, &font_12, 0x7FE0B0);
    lv_obj_remove_flag(zh, LV_OBJ_FLAG_CLICKABLE);

    /* English 暂不提供：所有页面文案仍是中文，
     * 行如果可点就是一个会骗人的开关。整行变灰、不可点。 */
    lv_obj_t *en = uiw_box_bd(s, 14, 96, 532, 44, 0x14161A, 0x262A31, 8);
    uiw_text(en, "English", 16, 12, &font_14, 0x555B64);
    uiw_text_r(en, "暂未提供", 16, 14, &font_12, 0x555B64);
    lv_obj_remove_flag(en, LV_OBJ_FLAG_CLICKABLE);

    uiw_text(s, "更多语言将在后续版本提供", 14, 150, &font_12, C_T3);
    return s;
}

/* ============================================================
 * 显示与亮度
 * ============================================================ */

/* 息屏档位的点击回调：带下标。uiw_click 的 arg 是编译期常量，
 * 四个 chip 需要不同值，所以用专用回调 + user_data 带下标。 */
static void offscreen_chip_cb(lv_event_t *e)
{
    ui_do_act(ACT_SET_OFFSCREEN, (int)(intptr_t)lv_event_get_user_data(e));
}

/* ---- 亮度：44px 滑条替代 8 个 54×22 的小方块 ----
 *
 * 为什么改：8 个格子每格只有 22px 高、54px 宽，手指根本点不准；
 * 而且"点第几格 = 第几档"要求用户先数格子。滑条可以连续拖，
 * 左右各一个 48×44 的步进键保留"精确调一档"的能力。 */
static lv_obj_t *s_pct_lbl;
static lv_obj_t *s_seek_fill;
static lv_obj_t *s_seek_knob;

static void bright_step_cb(lv_event_t *e)
{
    int d = (int)(intptr_t)lv_event_get_user_data(e);
    int v = ui_state()->bright + d;
    if (v < 0) v = 0;
    if (v > 7) v = 7;
    ui_do_act(ACT_SET_BRIGHT, v);
}

static void bright_pct_set(int v)
{
    if (!s_pct_lbl) return;
    char b[16];
    if (v < 0) v = 0;
    if (v > 7) v = 7;
    snprintf(b, sizeof(b), "%d%%", ((v + 1) * 100 + 4) / 8);
    lv_label_set_text(s_pct_lbl, b);
}

/* 自绘滑条（不用 lv_slider）：
 *
 * 为什么：LVGL 横向滑条的旋钮尺寸 = 对象高度 × 高度，44px 的外框会画出
 * 44px 的大白圆，还叠着主题默认阴影 —— 在 560×170 上像一块膏药。
 * 自绘：外框仍是 400×44（热区足够大），轨道 10px、旋钮 28px。
 * 拖动只更新视觉，松手才派发 ACT_SET_BRIGHT（避免拖到一半页面被重建）。 */
static void bright_seek_render(int v)
{
    if (v < 0) v = 0;
    if (v > 7) v = 7;
    int kx = (400 - 28) * v / 7;
    if (s_seek_fill) lv_obj_set_width(s_seek_fill, kx + 14);
    if (s_seek_knob) lv_obj_set_x(s_seek_knob, kx);
    bright_pct_set(v);
}

static int bright_seek_value_at(lv_obj_t *bar, int px)
{
    lv_area_t a;
    lv_obj_get_coords(bar, &a);
    int rel = px - a.x1;
    if (rel < 0) rel = 0;
    if (rel > 399) rel = 399;
    int v = rel * 8 / 400;
    return v > 7 ? 7 : v;
}

static void bright_seek_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *bar = lv_event_get_current_target(e);

    lv_point_t p;
    lv_indev_t *indev = lv_indev_get_act();
    if (!indev) return;
    lv_indev_get_point(indev, &p);

    int v = bright_seek_value_at(bar, (int)p.x);
    bright_seek_render(v);

    if (code == LV_EVENT_RELEASED) {
        ui_do_act(ACT_SET_BRIGHT, v);
    }
}

lv_obj_t *ui_page_build_bright(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    ui_state_t *st = ui_state();
    uiw_chrome(s, "显示与亮度", NULL, 0);

    char pct[8];
    snprintf(pct, sizeof(pct), "%d%%", ui_state_bright_pct());
    s_pct_lbl = uiw_text_r(s, pct, 14, 11, &fontb_12, C_T1);

    /* ---- 第一行：− / 滑条 / + ---- */
    lv_obj_t *minus = uiw_box_bd(s, 14, 44, 48, 44, 0x16181D, 0x2C3037, 8);
    lv_obj_t *lm = uiw_text(minus, "-", 0, 0, &font_24, C_T1);
    lv_obj_center(lm);
    lv_obj_add_flag(minus, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(minus);
    lv_obj_add_event_cb(minus, bright_step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)-1);

    /* 自绘滑条外框：400×44 透明热区，内部画 10px 轨道 + 28px 旋钮 */
    lv_obj_t *seek = lv_obj_create(s);
    lv_obj_remove_flag(seek, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(seek, 70, 44);
    lv_obj_set_size(seek, 400, 44);
    lv_obj_set_style_bg_opa(seek, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(seek, 0, 0);
    lv_obj_set_style_radius(seek, 0, 0);
    lv_obj_set_style_pad_all(seek, 0, 0);
    lv_obj_add_flag(seek, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(seek, bright_seek_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(seek, bright_seek_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(seek, bright_seek_cb, LV_EVENT_RELEASED, NULL);

    uiw_box(seek, 0, 17, 400, 10, 0x20242B, 5);
    s_seek_fill = uiw_box(seek, 0, 17, 14, 10, 0xD9DEE5, 5);
    s_seek_knob = uiw_box(seek, 0, 8, 28, 28, 0xECEEF1, 14);
    bright_seek_render(st->bright);

    lv_obj_t *plus = uiw_box_bd(s, 478, 44, 48, 44, 0x16181D, 0x2C3037, 8);
    lv_obj_t *lp = uiw_text(plus, "+", 0, 0, &font_24, C_T1);
    lv_obj_center(lp);
    lv_obj_add_flag(plus, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(plus);
    lv_obj_add_event_cb(plus, bright_step_cb, LV_EVENT_CLICKED, (void *)(intptr_t)1);

    /* ---- 第二行：自动息屏 4 档，110×44 ---- */
    uiw_text(s, "自动息屏", 14, 111, &font_12, C_T2);
    static const char *const offlab[4] = { "5 分钟", "10 分钟", "30 分钟", "永不" };
    for (int i = 0; i < 4; i++) {
        int x = 70 + i * 118;
        int on = (i == st->off_idx);
        lv_obj_t *c = uiw_chip(s, x, 96, 110, 44, offlab[i], on, 0x9CCBF0);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        uiw_make_pressable(c);
        lv_obj_add_event_cb(c, offscreen_chip_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    uiw_text(s, "拖动后生效 · 电脑关闭时才会自动息屏", 14, 150, &font_12, C_T3);
    return s;
}

/* ============================================================
 * 端口状态（只读详情）
 * ============================================================ */

/**
 * 一行端口详情。
 *
 * V1.7 只读架构：这里**不提供任何开关/断电/恢复按钮**，
 * 只展示测到的电流电压与状态。文案不用"故障"，因为 MCU 无法干预端口电源。
 */
static void portstate_row_data(int i, char *detail, size_t dn,
                               const char **state, uint32_t *scol, uint32_t *tcol)
{
    const bsp_state_t *bs = bsp_board_state();
    const mon_sample_t *m = &bs->mon[i];
    hub_speed_t spd = bs->hub.port[i].speed;
    bool anomaly = (bs->anomaly_mask >> i) & 1;

    if (!m->valid) {
        snprintf(detail, dn, "-- · --");
        *state = "读不到"; *scol = C_T3; *tcol = C_T3;
        return;
    }
static const char *const spd_txt[] = { "未连接", "1.5M", "12M", "480M", "5G" };
    int si = (spd >= 0 && spd <= 4) ? spd : 0;
    snprintf(detail, dn, "%.2fA · %s",
             (double)(m->current_ma / 1000.0f), spd_txt[si]);
    if (anomaly) {
        *state = "疑似限流"; *scol = C_AMBER; *tcol = C_T2;
    } else if (spd == HUB_SPD_NONE && m->current_ma <= 50.0f) {
        *state = "空闲"; *scol = C_IDLE; *tcol = C_T3;
    } else {
        *state = "供电中"; *scol = C_GREEN; *tcol = C_T2;
    }
}

static void port_ro(lv_obj_t *p, int x, int y, int right,
                    const char *tag, const char *detail, const char *state,
                    uint32_t scol, uint32_t tcol,
                    lv_obj_t **detail_out, lv_obj_t **state_out)
{
    uiw_text(p, tag, x, y, &fontb_14, C_T1);
    *detail_out = uiw_text(p, detail, x + 38, y + 3, &font_12, tcol);
    /* right 是**本列**的右边界，不是整屏右边界。
     * 原来左列状态也按整屏右对齐（pad 292-x = 272），结果“供电中”
     * 跑到右列 4# 前面，和 4# 的 tag 叠在一起。 */
    *state_out = uiw_text_r(p, state, 560 - right, y + 3, &font_12, scol);
}

lv_obj_t *ui_page_build_portstate(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    uiw_chrome(s, "端口状态", "6 口 · 实时", 0x7FE0B0);

    /* 两列之间画一条淡分隔线，避免 3# 的右边界和 4# 的 tag 看起来连在一起 */
    uiw_vline(s, 280, 38, 78, 0x1D2128);

    for (int i = 0; i < 6; i++) {
        /* 左列 20..270，右列 292..548；状态文字按**列右边界**对齐 */
        int x     = (i < 3) ? 20 : 292;
        int right = (i < 3) ? 270 : 548;
        int y     = 40 + (i % 3) * 27;

        char tag[8];
        snprintf(tag, sizeof(tag), "%d#", i + 1);

        char detail[32];
        const char *state;
        uint32_t scol, tcol;
        portstate_row_data(i, detail, sizeof(detail), &state, &scol, &tcol);
        port_ro(s, x, y, right, tag, detail, state, scol, tcol,
                &s_ps_detail[i], &s_ps_state[i]);
    }

    /* 底部电流校准入口：先进入确认页，确认空载后再采样并写 NVS。 */
    lv_obj_t *cal = uiw_box_bd(s, 20, 120, 520, 44, 0x16181D, 0x2C3037, 8);
    uiw_text(cal, "电流校准", 12, 11, &font_14, C_T1);
    lv_obj_add_flag(cal, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(cal);
    lv_obj_add_event_cb(cal, calib_entry_open_cb, LV_EVENT_CLICKED, NULL);
    return s;
}

/** 端口状态子页 5Hz 原地刷新：电流/握手档位/空闲/供电中状态。 */
void ui_page_portstate_tick(void)
{
    if (!ui_shell_sub_is(ui_page_build_portstate)) return;
    for (int i = 0; i < 6; i++) {
        if (!s_ps_detail[i] || !s_ps_state[i]) continue;
        char detail[32];
        const char *state;
        uint32_t scol, tcol;
        portstate_row_data(i, detail, sizeof(detail), &state, &scol, &tcol);
        if (strcmp(lv_label_get_text(s_ps_detail[i]), detail) != 0)
            lv_label_set_text(s_ps_detail[i], detail);
        if (strcmp(lv_label_get_text(s_ps_state[i]), state) != 0)
            lv_label_set_text(s_ps_state[i], state);
        lv_obj_set_style_text_color(s_ps_detail[i], lv_color_hex(tcol), 0);
        lv_obj_set_style_text_color(s_ps_state[i], lv_color_hex(scol), 0);
    }
}

static void calib_entry_open_cb(lv_event_t *e)
{
    (void)e;
    ui_shell_open_sub_top(ui_page_build_calib_confirm);
}

static void calib_back_cb(lv_event_t *e)
{
    (void)e;
    ui_shell_back();
}

static void calib_start_cb(lv_event_t *e)
{
    (void)e;
    if (!s_calib_status || !s_calib_start) return;
    lv_obj_add_state(s_calib_start, LV_STATE_DISABLED);
    lv_label_set_text(s_calib_status, "正在校准…");
    esp_err_t err = bsp_monitor_zero_calibrate();
    if (err == ESP_OK) {
        lv_label_set_text(s_calib_status, "校准完成");
        lv_obj_set_style_text_color(s_calib_status, lv_color_hex(C_GREEN), 0);
    } else {
        lv_label_set_text(s_calib_status, "校准失败，请检查 USB 设备");
        lv_obj_set_style_text_color(s_calib_status, lv_color_hex(C_AMBER), 0);
        lv_obj_remove_state(s_calib_start, LV_STATE_DISABLED);
    }
}

/** 电流校准确认页：先提示断开除 ESP32 外的所有 USB 设备。 */
static lv_obj_t *ui_page_build_calib_confirm(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    uiw_chrome(s, "电流校准", NULL, C_T3);
    uiw_text(s, "请先断开所有 USB 设备", 20, 42, &font_14, C_T1);
    s_calib_status = uiw_text(s, "", 20, 80, &font_12, C_T3);

    s_calib_start = uiw_box_bd(s, 20, 120, 250, 44, 0x16181D, 0x2C3037, 8);
    uiw_text_c(s_calib_start, "开始校准", 0, 11, 250, 20, &font_14, C_T1);
    lv_obj_add_flag(s_calib_start, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(s_calib_start);
    lv_obj_add_event_cb(s_calib_start, calib_start_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *back = uiw_box_bd(s, 290, 120, 250, 44, 0x16181D, 0x2C3037, 8);
    uiw_text_c(back, "返回", 0, 11, 250, 20, &font_14, C_T1);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(back);
    lv_obj_add_event_cb(back, calib_back_cb, LV_EVENT_CLICKED, NULL);
    return s;
}

/* ============================================================
 * 关于
 * ============================================================ */

/** 检查更新整行热区的点击 */
static void upd_row_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    ui_do_act(ACT_OPEN_UPDATE, 0);
}

lv_obj_t *ui_page_build_about(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    const esp_app_desc_t *d = esp_app_get_description();
    const ota_info_t *oi = ota_get_info();

    char verline[48];
    snprintf(verline, sizeof(verline), "v%s", d ? d->version : "?");

    uiw_chrome(s, "关于", verline, C_T3);

    uiw_row2l(s, 38, "型号", "USB3-HUB-6P",  C_T1, 1, &fontb_12);
    uiw_row2l(s, 62, "版本", verline,        C_T1, 1, &fontb_12);
    uiw_row2l(s, 86, "接口", "USB 3.0 · 6 口", C_T1, 1, &fontb_12);

    /* ---- 底部两个 44px 动作：检查更新 / 长按恢复出厂 ---- */
    const char *hint = NULL;
    uint32_t hcol = C_T3;
    switch (oi ? oi->state : OTA_ST_IDLE) {
    case OTA_ST_CHECKING:    hint = "正在检查…";        hcol = C_T3; break;
    case OTA_ST_UP_TO_DATE:  hint = "已是最新";          hcol = 0x7FE0B0; break;
    case OTA_ST_AVAILABLE:
        hint = oi->new_ver[0] ? oi->new_ver : "有新版本";
        hcol = 0x7FE0B0; break;
    case OTA_ST_DOWNLOADING: hint = "正在下载…";        hcol = C_AMBER; break;
    case OTA_ST_REBOOT:      hint = "即将重启";          hcol = C_AMBER; break;
    case OTA_ST_FAILED:      hint = "检查失败";          hcol = C_RED; break;
    default:                 hint = "点此检查";          hcol = C_LINK; break;
    }

    /* 整行 320×44 可点：原入口是 266×32 的透明热区，高只有 32px。 */
    lv_obj_t *upd = uiw_box_bd(s, 14, 112, 320, 44, 0x16181D, 0x2C3037, 8);
    uiw_text(upd, "检查更新", 14, 11, &font_14, C_T1);
    uiw_text(upd, hint, 92, 14, &font_12, hcol);
    uiw_chevron(upd, 294, 17, C_T3);
    lv_obj_add_flag(upd, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(upd);
    lv_obj_add_event_cb(upd, upd_row_cb, LV_EVENT_CLICKED, NULL);

    /* 不可逆操作：进度条用红色。恢复出厂会擦配置并重启。 */
    uiw_hold_btn(s, 354, 112, 190, 44, "长按 2 秒，恢复出厂", "已恢复",
                 2000, 0x16181D, 0x2C3037, 0xCFD3D9, C_RED, ACT_FACTORY_RESET);

    return s;
}

/* ============================================================
 * 异常提示（只读）
 * ============================================================ */
lv_obj_t *ui_page_build_fault(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    const bsp_state_t *bs = bsp_board_state();
    if (bs->ovc_mask) {
        static const char *const names[BSP_MON_CH_NUM] = { "A1", "A2", "A3", "A4", "A5", "C6" };
        int cnt = 0;
        for (int i = 0; i < BSP_MON_CH_NUM; i++) if ((bs->ovc_mask >> i) & 1) cnt++;
        char right[24];
        snprintf(right, sizeof(right), "%d 路保护", cnt);
        uiw_chrome(s, "过流保护", right, C_AMBER);
        /* 按 CH637 的两个 PWREN/OVCUR 组显示：A1/A2/A3 与 A4/A5/C6。 */
        for (int g = 0; g < 2; g++) {
            bool group_hit = ((bs->ovc_mask >> (g * 3)) & 0x07) != 0;
            /* 发生过流的组用琥珀色边框，正常的整组用绿色边框。 */
            lv_obj_t *card = uiw_box_bd(s, 12 + g * 274, 40, 262, 76,
                                        C_CARD, group_hit ? C_AMBER_B : C_GREEN_B, 10);
            uiw_text(card, g == 0 ? "A1 / A2 / A3 组" : "A4 / A5 / C6 组",
                     14, 8, &font_12, group_hit ? C_T2 : C_GREEN);
            for (int k = 0; k < 3; k++) {
                int i = g * 3 + k;
                bool hit = ((bs->ovc_mask >> i) & 1) != 0;
                int cx = 12 + k * 80;
                uiw_box_bd(card, cx, 30, 70, 30,
                           hit ? C_AMBER_D : C_CARD, hit ? C_AMBER_B : C_LINE, 6);
                uiw_text_c(card, names[i], cx, 37, 70, 20, &font_12,
                           hit ? C_AMBER : C_T3);
            }
        }
        uiw_pill_btn(s, 210, 124, 140, 32, "重置检测",
                     0x243140, 0x3C4B5E, C_T1, ACT_OVC_RESET);
        return s;
    }
    uint8_t any = (uint8_t)(bs->anomaly_mask | bs->ovc_mask);
    int n = 0;
    for (int i = 0; i < BSP_MON_CH_NUM; i++) if ((any >> i) & 1) n++;

    char right[24];
    snprintf(right, sizeof(right), "%d 项", n);
    uiw_chrome(s, "异常提示", right, n ? C_AMBER : C_T3);

    if (n == 0) {
        uiw_text(s, "当前没有异常", 20, 60, &font_14, C_T2);
        uiw_text(s, "各端口电流都在正常范围内", 20, 86, &font_12, C_T3);
        return s;
    }

    int row = 0;
    for (int i = 0; i < BSP_MON_CH_NUM && row < 3; i++) {
        if (!((any >> i) & 1)) continue;
        int y = 38 + row * 30;

        char tag[8];
        snprintf(tag, sizeof(tag), "%d#", i + 1);
        uiw_text(s, tag, 20, y, &fontb_14, C_T1);

        if ((bs->ovc_mask >> i) & 1) {
            uiw_text(s, "VBUS 已降到 0V", 58, y + 3, &font_12, C_RED);
            uiw_tri(s, 300, y + 2, C_RED);
            uiw_text(s, "过流保护", 316, y + 3, &font_12, C_RED);
        } else {
            char detail[48];
            snprintf(detail, sizeof(detail), "峰值 %umA · 基准 %umV",
                     (unsigned)bs->anomaly_peak_ma[i],
                     (unsigned)bs->anomaly_vbus_ref_mv);
            uiw_text(s, detail, 58, y + 3, &font_12, C_AMBER);

            uiw_tri(s, 300, y + 2, C_AMBER);
            uiw_text(s, "疑似限流", 316, y + 3, &font_12, C_AMBER);
        }
        row++;
    }

    uiw_hline(s, 14, 128, 532, 0x1A1E25);
    /* 只读架构的关键说明：不能写成"已断开/已保护"，MCU 没有断电能力 */
    if (bs->ovc_mask)
        uiw_text(s, "过流保护已锁存：请移除负载并重新插拔 HUB 恢复", 14, 134, &font_12, C_RED);
    else
        uiw_text(s, "这只是提示，不会自动断电", 14, 134, &font_12, C_T3);
    return s;
}
