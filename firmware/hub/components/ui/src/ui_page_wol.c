/**
 * @file ui_page_wol.c
 * @brief 远程开机页（P4）：主机卡 + 长按开机图片按钮 + 进度环
 *
 * **一比一还原 sim/main.c 的 build_wol() / wake_image_button()。**
 * 位图资源就是 sim/wake_img.c 那一份（72×72 RGB565 ×3 张，共 30.4KB），
 * 作为 const 数组存在 Flash，运行时按需解码进 LVGL 缓存，不占 RAM。
 *
 * 下面每一条注释都是模拟器上真实踩过的坑，改动前请先读：
 *   ① 进度环必须**建在按钮之后**（Z 序在上）。图片是 72×72 方形、
 *      四角填不透明 C_BG，对角半径 50.9 > 环半径 42.5，环若在下层，
 *      四个方角会各切掉环的一段。给按钮设的 clip_corner 只裁背景/边框，
 *      对 imagebutton 的图片内容无效，只能靠 Z 序。
 *   ② arc 三个 part 的 padding 都必须显式清零。lv_arc.c 里 indicator 半径是
 *      `arc_r - LV_MAX4(INDICATOR 的 padding)`，只给 MAIN 设 pad=0 时
 *      INDICATOR 仍用默认 padding → **进度弧比底环小一圈**，
 *      看着像两条不同大小的环。
 *   ③ 底环颜色不能太暗。0x1E242B 与页面底色 0x0E1013 几乎一样，
 *      暗环贴着色看不见，只剩进度弧显眼 —— 视觉上像"进度弧浮在更小的底环外面"。
 *      0x2E3945 能看清完整轨迹。
 *   ④ 只在静止态覆盖进度初值：长按进行中页面若被重建，
 *      不能把进度打回 0（否则"长按没反应、到点突然变整圈"）。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "ui_indev.h"

#include "wol.h"
#include "hostlink.h"
#include "bsp_board.h"
#include "wake_img.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>

#define BTN_CX        470
#define BTN_CY        82
#define WOL_HOLD_MS   3000          /* 长按判定：3 秒 */
#define WOL_OUT_RADIUS 110          /* 长按期间允许大范围移动，避免手指轻微滑动就失败 */
#define WOL_RELEASE_GRACE_MS 350    /* 短时触点丢失/抖动宽限：连续超过此时间才取消 */
#define WOL_OUT_GRACE_MS     350    /* 明显移出容错区持续此时间才取消 */

/* 长按状态（页面级静态，与模拟器一致） */
static lv_timer_t *s_wake_tmr;
static int         s_wake_ms;
static int64_t     s_wake_start_us;
static int64_t     s_miss_since_us;
static int64_t     s_out_since_us;
static lv_obj_t   *s_wake_arc;
static lv_obj_t   *s_wake_page;
static int         s_wake_progress;
static uint32_t    s_target_version;
static int         s_last_pc_on = -1;
static bool        s_last_rshut;

static void wake_abort(void)
{
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_ms = 0;
    s_wake_progress = 0;
    s_miss_since_us = 0;
    s_out_since_us = 0;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, 0);
}

static void wake_tick_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    uint16_t tx = 0, ty = 0;
    bool pressed = false;
    if (!ui_indev_last_point(&tx, &ty, &pressed)) pressed = false;
    int64_t now = esp_timer_get_time();
    if (now < s_wake_start_us) s_wake_start_us = now;

    /* 长按用绝对墙钟计时；LVGL 的 RELEASED/PRESS_LOST 不再直接取消。
     * 手指轻移、压力变化或触摸 INT 的短时毛刺都不能打断一次已经开始的
     * 长按；只有"持续没有触点"或"持续移出大容错区"超过宽限时间才取消。 */
    if (!pressed) {
        if (s_miss_since_us == 0) s_miss_since_us = now;
        if (now - s_miss_since_us >= (int64_t)WOL_RELEASE_GRACE_MS * 1000) wake_abort();
        return;                 /* 触点短暂丢失期间冻结进度，恢复后墙钟继续 */
    }
    s_miss_since_us = 0;

    int dx = (int)tx - BTN_CX;
    int dy = (int)ty - BTN_CY;
    if (dx * dx + dy * dy > WOL_OUT_RADIUS * WOL_OUT_RADIUS) {
        if (s_out_since_us == 0) s_out_since_us = now;
        if (now - s_out_since_us >= (int64_t)WOL_OUT_GRACE_MS * 1000) wake_abort();
        return;
    }
    s_out_since_us = 0;

    s_wake_ms = (int)((now - s_wake_start_us) / 1000);
    if (s_wake_ms > 10 * 60 * 1000) {
        wake_abort();
        return;
    }
    int p = (s_wake_ms >= WOL_HOLD_MS) ? 100 : s_wake_ms * 100 / WOL_HOLD_MS;
    s_wake_progress = p;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, p);   /* 控件自带 invalidate */

    if (s_wake_ms >= WOL_HOLD_MS) {
        if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
        s_wake_progress = 100;
        ui_do_act(ACT_WOL_DONE, 0);
    }
}

static void wake_pressed_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    /* 宽限期内触摸重新出现时继续同一次长按，不把已积累的时间清零。 */
    if (s_wake_tmr) {
        s_miss_since_us = 0;
        s_out_since_us = 0;
        return;
    }
    s_wake_ms = 0;
    s_wake_start_us = esp_timer_get_time();
    s_miss_since_us = 0;
    s_out_since_us = 0;
    s_wake_progress = 0;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, 0);
    s_wake_tmr = lv_timer_create(wake_tick_cb, 30, NULL);
}

/** 页面销毁：清定时器并断开 arc 句柄，避免 invalidate 野指针 */
static void page_free_cb(lv_event_t *e)
{
    /* 页面重建时旧页是异步删除的：旧页的 DELETE 回调若直接把全局 arc
     * 指针清空，会把新页刚绑定的 arc 也清掉，长按就没有进度条了。 */
    if (lv_event_get_target(e) != s_wake_page) return;
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_arc = NULL;
    s_wake_page = NULL;
    s_wake_ms = 0;
    s_miss_since_us = 0;
    s_out_since_us = 0;
}

/**
 * 开机按钮（与 sim/main.c 的 wake_image_button 逐行对应）。
 *
 * @param st 0 待机（琥珀） / 1 按压中（琥珀，半环） / 2 已开机（绿，满环）
 */
static lv_obj_t *wake_image_button(lv_obj_t *p, int cx, int cy, int st)
{
    static const lv_image_dsc_t *const imgs[3] = {
        &wake_img_normal, &wake_img_press, &wake_img_on
    };
    uint32_t accent   = (st == 2) ? C_GREEN : C_AMBER;
    int      progress = (st == 2) ? 100 : (st == 1 ? 50 : 0);

    /* 重建时先清掉上一次可能还在跑的长按计时 */
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_ms = 0;
    s_wake_arc = NULL;
    s_miss_since_us = 0;
    s_out_since_us = 0;

    /* ⚠ 只在静止态覆盖初值：长按进行中页面若被重建，不能把进度打回 0 */
    if (!s_wake_tmr) {
        s_wake_progress = progress;
    }

    /* ---- 图片按钮：mid/right 传 NULL = 不做九宫格拉伸，只画一张 72×72 ---- */
    lv_obj_t *btn = lv_imagebutton_create(p);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_RELEASED, imgs[st], NULL, NULL);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_PRESSED,  imgs[st], NULL, NULL);
    lv_obj_set_size(btn, 72, 72);
    lv_obj_set_pos(btn, cx - 36, cy - 36);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    /* 图片是方形、四角填了 C_BG 当"透明"。给按钮设圆形裁剪，
     * 让方角在视觉上真正消失（否则圆环外侧能看到四个直角，显廉价）。 */
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(btn, true, 0);

    lv_obj_add_event_cb(btn, wake_pressed_cb, LV_EVENT_PRESSED, NULL);
    /* 不再用 LV_EVENT_RELEASED / LV_EVENT_PRESS_LOST 直接取消：LVGL 在手指
     * 稍微滑出控件时会发 PRESS_LOST，之前正是它把长按立即打断。取消逻辑
     * 统一交给 wake_tick_cb 的墙钟 + 宽限时间；真正的持续松手/持续移出仍会取消。 */
    lv_obj_set_ext_click_area(btn, 26);

    /* ---- 进度环：必须在按钮之后创建（Z 序在上），原因见文件头 ① ---- */
    lv_obj_t *arc = lv_arc_create(p);
    /* 88 而不是 100：100 时半径 48，环顶会顶到状态栏；88 对应半径 42.5 */
    lv_obj_set_size(arc, 88, 88);
    lv_obj_set_pos(arc, cx - 44, cy - 44);
    /* 三个 part 的 padding 都必须清零，原因见文件头 ② */
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_SCROLLABLE);
    /* arc 叠在按钮之上，MAIN 背景必须透明，否则会盖住整个按钮 */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_shadow_width(arc, 0, LV_PART_INDICATOR);

    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_bg_angles(arc, 0, 360);      /* 底环整圈 */
    lv_arc_set_rotation(arc, 270);          /* 0° 转到 12 点 → 进度从 12 点顺时针长 */
    lv_arc_set_value(arc, s_wake_progress);

    /* 底环颜色不能太暗，原因见文件头 ③ */
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x2E3945), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);

    lv_obj_set_style_arc_color(arc, lv_color_hex(accent), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(arc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);

    /* 不要旋钮 */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_arc_width(arc, 0, LV_PART_KNOB);

    s_wake_arc = arc;
    return btn;
}

lv_obj_t *ui_page_build_wol(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    ui_state_t *st = ui_state();

    /* 页面销毁要清定时器与 arc 句柄 */
    s_wake_tmr = NULL;
    s_wake_arc = NULL;
    s_wake_page = s;
    s_wake_ms = 0;
    s_miss_since_us = 0;
    s_out_since_us = 0;
    lv_obj_add_event_cb(s, page_free_cb, LV_EVENT_DELETE, NULL);

    bool armed = wol_has_target();
    bool pc_on = hostlink_is_online();
    bool can_shutdown = pc_on && st->remote_shutdown;
    bool usable = can_shutdown || (!pc_on && armed);
    s_target_version = wol_target_version();
    s_last_pc_on = pc_on ? 1 : 0;
    s_last_rshut = st->remote_shutdown;

    /* ---- 左侧主机卡 330×126（y=26..152；页码点在 164..167） ---- */
    uiw_box_bd(s, 24, 26, 330, 126, C_CARD, C_LINE, 9);

    /* 主机名：wol 组件只存 MAC 不存主机名，所以这里不编造 DESKTOP-xxxx。
     * 屏上的字必须对得上实物（这是文案口径的硬规则）。 */
    uiw_text(s, "这台电脑", 42, 40, &fontb_20, C_T1);

    if (can_shutdown) {
        uiw_text(s, armed ? wol_target_str() : "电脑在线", 42, 72, &font_12, C_T2);
        uiw_text(s, armed ? "电脑 MAC 已保存" : "电脑已连接", 152, 72, &font_12, C_T3);
        uiw_dot(s, 42, 104, 7, C_GREEN);
        uiw_text(s, "电脑在线 · 可发送关机指令", 56, 100, &font_12, 0x7FD8B4);
    } else if (armed) {
        uiw_text(s, wol_target_str(), 42, 72, &font_12, C_T2);
        uiw_text(s, "电脑 MAC 已保存", 152, 72, &font_12, C_T3);
        uiw_dot(s, 42, 104, 7, C_AMBER);
        uiw_text(s, "已保存 · 可远程开机", 56, 100, &font_12, 0xF0C572);
    } else {
        uiw_text(s, "还没有保存电脑 MAC", 42, 72, &font_12, C_T3);
        uiw_dot(s, 42, 108, 7, C_IDLE);
        uiw_text(s, "请在电脑端的设备配置里填写", 56, 104, &font_12, C_T3);
    }

    /* 广播地址：由 IP+掩码算出，未联网时为空。
     * 位置从 y=132 提到 124：132 + 13px 行高 = 145，会顶出 330×112 卡片
     * 的底边（卡片 y=34..146），用户看到的就是"广播 --"压线/溢出。
     * 未取到地址时写"未获取"，不再显示容易误解的 "--"。 */
    if (armed && !can_shutdown) {
        const char *bc = wol_bcast_str();
        char bb[44];
        if (bc && bc[0] && strcmp(bc, "--") != 0) {
            snprintf(bb, sizeof(bb), "网络地址 %s", bc);
        } else {
            snprintf(bb, sizeof(bb), "网络地址未获取");
        }
        uiw_text(s, bb, 42, 128, &font_12, C_T3);
    }

    /* ---- 右侧：图片按钮 + 进度环 + 提示 ---- */
    {
        /* 未登记 MAC 时用待机图（视觉上"未激活"），且不加 CLICKABLE，
         * 避免用户长按半天没反应却不知道为什么。 */
        int vis = pc_on ? 2 : ((st->wake_state == 2) ? 2 : 0);
        lv_obj_t *btn = wake_image_button(s, BTN_CX, BTN_CY, vis);
        if (usable && btn) {
            /* wake_image_button 内部已挂 PRESSED/RELEASED 回调，
             * 但 CLICKABLE 要在这里补：lv_imagebutton 默认可点，
             * 显式添加是为了让"未登记就不响应"的意图在代码里看得见。 */
            lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        }
    }

    uiw_text_c(s, can_shutdown ? "长按 3 秒关机" :
                  (usable ? "长按 3 秒开机" : "未设置 · 不可用"),
               BTN_CX - 60, 134, 120, 14, &font_12, usable ? C_T2 : C_T3);

    return s;
}

/** 上位机/网页显式保存或修改 MAC 后，WOL 页按版本号原地重建。 */
void ui_page_wol_tick(void)
{
    if (ui_shell_in_sub()) return;
    if (ui_shell_cur_page() != UI_PG_WOL) return;
    /* 长按进行中不因上位机在线状态/配置刷新而重建页面（重建会删除长按定时器）。 */
    if (s_wake_tmr) return;
    int pc_on = hostlink_is_online() ? 1 : 0;
    bool rshut = ui_state()->remote_shutdown;
    if (wol_target_version() != s_target_version ||
        pc_on != s_last_pc_on || rshut != s_last_rshut) {
        ui_shell_rebuild_page(UI_PG_WOL);
    }
}

bool ui_page_wol_holding(void)
{
    return s_wake_tmr != NULL;
}
