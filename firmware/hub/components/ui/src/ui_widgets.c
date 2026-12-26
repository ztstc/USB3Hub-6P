/**
 * @file ui_widgets.c
 * @brief 公共绘图控件实现（从 sim/main.c 移植）
 *
 * 移植原则：
 *   · 版式、配色、字号、坐标**原样照搬**，不重新设计
 *   · 唯一改动是把 `static` 去掉、加 `uiw_` 前缀、把 "do_act(ACT_xxx, arg)"
 *     换成 "uiw_act(arg)" —— 动作语义由 ui.c 分派，页面不关心跳转去哪
 *
 * 注释里的坑都是模拟器上真实踩过的，删掉会重新踩。
 */

#include "ui_widgets.h"
#include "esp_log.h"

static const char *TAG = "uiw";
#include <string.h>
#include <stdio.h>
#include <math.h>

/* ---------------- 动作分派 ---------------- */

static uiw_act_cb_t s_act_cb;

void uiw_set_act_cb(uiw_act_cb_t cb) { s_act_cb = cb; }

void uiw_act(int arg)
{
    if (!s_act_cb) {
        /* 这个分支曾经静默吞掉所有按钮点击（uiw_set_act_cb 从未被调用）。
         * 留一条显眼日志，万一以后再出现"按钮全都没反应"，一眼能看出原因。 */
        static bool warned;
        if (!warned) {
            warned = true;
            ESP_LOGE(TAG, "动作回调未注册！uiw_set_act_cb 没被调用，arg=%d 被丢弃", arg);
        }
        return;
    }
    s_act_cb(arg);
}

/* 点击回调：把 user_data 里的 arg 交给 uiw_act */
static void act_event_cb(lv_event_t *e)
{
    int arg = (int)(intptr_t)lv_event_get_user_data(e);
    ESP_LOGI(TAG, "点击 → 动作 %d", arg);
    uiw_act(arg);
}

/* ---------------- 基础构件 ---------------- */

lv_obj_t *uiw_screen(lv_obj_t *parent)
{
    lv_obj_t *s = parent ? lv_obj_create(parent) : lv_obj_create(NULL);
    lv_obj_set_size(s, UIW_W, UIW_H);
    lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
    /* 主页面和子页都保持不透明。曾试过主页面 TRANSP + 根 screen 铺一次背景，
     * 实测反而更慢：ports 48.5ms→72ms，wave 44.5ms→58ms。
     * 透明页面会让整页绘制进入混合路径，省下的背景 fill 远不够抵消。 */
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s, 0, 0);
    lv_obj_set_style_radius(s, 0, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_set_style_shadow_width(s, 0, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

lv_obj_t *uiw_box(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, int r)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    /* 纯装饰盒子默认就会带 CLICKABLE，会盖在按钮上抢走点击 ——
     * 实测 hits 清单里连状态栏 WiFi 格、页码点都被当成"可点控件"。
     * 统一在这里去掉；需要点击的控件由 uiw_click()/uiw_hit_area() 再加回来。 */
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    /* 明确禁用阴影：默认主题的 btn 样式带 shadow，虽然本项目没用到
     * lv_button，但以后误用/换主题时这里兜底。阴影在软件渲染里要做
     * 高斯近似，是小屏最贵的样式之一。 */
    lv_obj_set_style_shadow_width(o, 0, 0);
    return o;
}

lv_obj_t *uiw_box_bd(lv_obj_t *p, int x, int y, int w, int h,
                     uint32_t bg, uint32_t bd, int r)
{
    lv_obj_t *o = uiw_box(p, x, y, w, h, bg, r);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(bd), 0);
    return o;
}

lv_obj_t *uiw_text(lv_obj_t *p, const char *s, int x, int y,
                   const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_line_space(l, 0, 0);
    return l;
}

lv_obj_t *uiw_text_r(lv_obj_t *p, const char *s, int pad, int y,
                     const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = uiw_text(p, s, 0, y, f, col);
    lv_obj_align(l, LV_ALIGN_TOP_RIGHT, -pad, y);
    return l;
}

lv_obj_t *uiw_text_c(lv_obj_t *p, const char *s, int x, int y, int w, int h,
                     const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = uiw_text(p, s, x, y, f, col);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, x, y);
    return l;
}

lv_obj_t *uiw_dot(lv_obj_t *p, int x, int y, int d, uint32_t col)
{
    return uiw_box(p, x, y, d, d, col, d / 2);
}

/* lv_line_set_points() 只存指针不复制，必须给每条线独立缓冲，
 * 否则同一 helper 多次调用会共用一份点数组（模拟器踩过：箭头全画到最后一处） */
static void line_free_cb(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

void uiw_polyline(lv_obj_t *p, const lv_point_precise_t *src, int n,
                  int lw, uint32_t col, int rounded)
{
    lv_point_precise_t *buf = lv_malloc(sizeof(lv_point_precise_t) * n);
    if (!buf) return;
    memcpy(buf, src, sizeof(lv_point_precise_t) * n);

    lv_obj_t *l = lv_line_create(p);
    lv_line_set_points(l, buf, n);
    lv_obj_set_style_line_width(l, lw, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_line_rounded(l, rounded ? true : false, 0);
    lv_obj_add_event_cb(l, line_free_cb, LV_EVENT_DELETE, buf);
}

void uiw_hline(lv_obj_t *p, int x, int y, int w, uint32_t col)
{
    lv_point_precise_t pts[2] = { { (lv_value_precise_t)x, (lv_value_precise_t)y },
                                  { (lv_value_precise_t)(x + w), (lv_value_precise_t)y } };
    uiw_polyline(p, pts, 2, 1, col, 0);
}

void uiw_vline(lv_obj_t *p, int x, int y, int h, uint32_t col)
{
    lv_point_precise_t pts[2] = { { (lv_value_precise_t)x, (lv_value_precise_t)y },
                                  { (lv_value_precise_t)x, (lv_value_precise_t)(y + h) } };
    uiw_polyline(p, pts, 2, 1, col, 0);
}

void uiw_tri(lv_obj_t *p, int x, int y, uint32_t col)
{
    lv_point_precise_t pts[4] = {
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)y },
        { (lv_value_precise_t)(x + 10), (lv_value_precise_t)(y + 9) },
        { (lv_value_precise_t)x, (lv_value_precise_t)(y + 9) },
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)y },
    };
    uiw_polyline(p, pts, 4, 1, col, 0);
}

void uiw_chevron(lv_obj_t *p, int x, int y, uint32_t col)
{
    lv_point_precise_t pts[3] = {
        { (lv_value_precise_t)x, (lv_value_precise_t)y },
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)(y + 5) },
        { (lv_value_precise_t)x, (lv_value_precise_t)(y + 10) },
    };
    uiw_polyline(p, pts, 3, 2, col, 1);
}

void uiw_back_arrow(lv_obj_t *p)
{
    /* 36px 子页头里的「←」：视觉 8×12，实际可点热区由 ui_shell 铺 64×44 */
    lv_point_precise_t pts[3] = { { 24, 12 }, { 18, 17 }, { 24, 22 } };
    uiw_polyline(p, pts, 3, 2, C_LINK, 1);
}

void uiw_wifi(lv_obj_t *p, int x, int y, int level, uint32_t on, uint32_t off, int h)
{
    int bs[4][2] = { {0, 35}, {23, 55}, {47, 75}, {70, 100} };   /* x%, height% */
    for (int i = 0; i < 4; i++) {
        int bh = h * bs[i][1] / 100;
        if (bh < 2) bh = 2;
        uiw_box(p, x + i * 4, y + h - bh, 3, bh, (i < level) ? on : off, 1);
    }
}

void uiw_wifi_off(lv_obj_t *p, int x, int y, int h)
{
    uiw_wifi(p, x, y, 0, C_GREEN, 0x3C424B, h);
    lv_point_precise_t sl[2] = { { (lv_value_precise_t)(x + 1), (lv_value_precise_t)(y + h) },
                                 { (lv_value_precise_t)(x + 17), (lv_value_precise_t)(y + 1) } };
    uiw_polyline(p, sl, 2, 3, C_BG, 1);        /* 挖空 */
    uiw_polyline(p, sl, 2, 2, 0xC8CED6, 1);    /* 亮线 */
}

/* 电源符号：开口圆环 + 顶部竖杠（折线画，缺口正对 12 点） */
void uiw_power_glyph(lv_obj_t *p, int cx, int cy, int r, uint32_t col, int lw)
{
    enum { N = 48 };
    lv_point_precise_t pts[N];
    for (int i = 0; i < N; i++) {
        float a = (310.0f + 280.0f * i / (N - 1)) * 3.14159265f / 180.0f;
        pts[i].x = cx + (int)(r * cosf(a) + 0.5f) - 1;
        pts[i].y = cy + (int)(r * sinf(a) + 0.5f) - 1;
    }
    uiw_polyline(p, pts, N, lw, col, 1);

    lv_point_precise_t bar[2] = {
        { (lv_value_precise_t)(cx - 1), (lv_value_precise_t)(cy - r - 2) },
        { (lv_value_precise_t)(cx - 1), (lv_value_precise_t)(cy - (int)(r * 0.25f)) },
    };
    uiw_polyline(p, bar, 2, lw, col, 1);
}

void uiw_switch(lv_obj_t *p, int x, int y, int on, uint32_t accent)
{
    uiw_box_bd(p, x, y, 34, 18, on ? 0x1E3A30 : 0x21252B,
               on ? 0x2B5C46 : 0x33383F, 9);
    uiw_dot(p, on ? x + 16 : x + 4, y + 4, 10, on ? accent : 0x6D747D);
}

/* ---------------- 按压反馈 ---------------- */

/* 按压反馈只做颜色变化，不再做 transform_scale。
 * transform_scale 会让 LVGL 为按钮建临时图层并做双线性缩放，
 * 每次点击 90+110ms 都在额外合成；560×170 的软件渲染下这是可感知的卡顿。
 * 颜色提亮/压暗已经足够告诉用户"按到了"。 */
static void press_down_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if (!o) return;

    /* 按下反馈分两类，都要"看得出来但不刺眼"：
     * ① 透明热区（bg_opa=TRANSP）：不再叠 20% 白（那是 alpha 混合，
     *    而且会盖住下面的文字）。改成 1px 不透明描边，零半透明像素。
     * ② 实心控件：把背景色朝白混 8%，用不透明色替换，
     *    不压 opacity（压 opacity 会透出黑底、看起来"变暗脏掉"）。 */
    lv_opa_t base = lv_obj_get_style_bg_opa(o, LV_PART_MAIN);
    if (base == LV_OPA_TRANSP) {
        lv_obj_set_style_border_width(o, 1, LV_STATE_PRESSED);
        lv_obj_set_style_border_color(o, lv_color_hex(0x4A5563), LV_STATE_PRESSED);
        lv_obj_set_style_border_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    } else {
        lv_color_t c  = lv_obj_get_style_bg_color(o, LV_PART_MAIN);
        lv_color_t hi = lv_color_mix(lv_color_hex(0xFFFFFF), c, 20);   /* ≈8% 提亮 */
        lv_obj_set_style_bg_color(o, hi, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    }
}

static void press_up_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if (!o) return;
    lv_opa_t base = lv_obj_get_style_bg_opa(o, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, base, LV_STATE_PRESSED);
    if (base == LV_OPA_TRANSP) {
        lv_obj_set_style_border_width(o, 0, LV_STATE_PRESSED);
    }
}

void uiw_make_pressable(lv_obj_t *o)
{
    if (!o) return;
    /* 底部按钮离页码点只有 2px；手指落在按钮下边缘时容易点到“空档”。
     * 扩大命中区，视觉尺寸不变。 */
    lv_obj_set_ext_click_area(o, 6);
    lv_obj_add_event_cb(o, press_down_cb, LV_EVENT_PRESSED,    NULL);
    lv_obj_add_event_cb(o, press_up_cb,   LV_EVENT_RELEASED,   NULL);
    lv_obj_add_event_cb(o, press_up_cb,   LV_EVENT_PRESS_LOST, NULL);
}

/* ---------------- 可点控件 ---------------- */

void uiw_click(lv_obj_t *o, int arg)
{
    if (!o) return;
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(o);
    lv_obj_add_event_cb(o, act_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
}

void uiw_click_quiet(lv_obj_t *o, int arg)
{
    if (!o) return;
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(o, 6);
    lv_obj_add_event_cb(o, act_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
}

/* 透明热区。子对象全部关掉可点，避免互相遮挡 —— 这是模拟器踩过的坑：
 * 热区盖在文字上时，文字若是 CLICKABLE 会吃掉点击。 */
static void disable_child_clicks(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(o, i);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        disable_child_clicks(c);
    }
}

lv_obj_t *uiw_hit_area(lv_obj_t *p, int x, int y, int w, int h, int arg)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    disable_child_clicks(o);
    /* arg < 0 表示"只建可点热区，不绑动作"，由调用方自己 add_event_cb。
     *
     * ⚠ 这个判断是必须的：原来无条件 uiw_click(o, arg)，
     * 而所有调用方都写 uiw_hit_area(..., 0)，0 正好等于 ACT_PAGE。
     * 于是热区上**同时有两个 CLICKED**：
     *   ① 内置的 act_event_cb → ui_do_act(ACT_PAGE, 0) → 跳到第 0 页（待机）
     *   ② 调用方挂的专用回调（打开城市页 / 切自动定位 / 检查更新）
     * 实测日志里点「检查更新」打出的是 "ACT 0 arg=0" + "go_page -> 0" ——
     * 页面直接跳回待机页，看起来就是"按钮点了乱跳/点了没反应"。
     */
    if (arg >= 0) uiw_click(o, arg);
    else {
        lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(o, 6);
    }
    return o;
}

lv_obj_t *uiw_hit_area_quiet(lv_obj_t *p, int x, int y, int w, int h, int arg)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    disable_child_clicks(o);
    /* 同上：arg < 0 = 不绑动作，交调用方自己挂回调 */
    if (arg >= 0) uiw_click_quiet(o, arg);
    else {
        lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(o, 6);
    }
    return o;
}

/* 按钮文字随高度升级：44px 高的手指友好按钮用 14px，小按钮仍 12px。
 * 14px 字库缺的生僻字会走 fallback 到 12px 全量字库，不会出方框。 */
static const lv_font_t *btn_font_for(int h)
{
    return (h >= 38) ? &font_14 : &font_12;
}

lv_obj_t *uiw_pill_btn(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                       uint32_t bg, uint32_t bd, uint32_t fg, int arg)
{
    lv_obj_t *b = uiw_box_bd(p, x, y, w, h, bg, bd, 8);
    lv_obj_t *t = lv_label_create(b);
    lv_label_set_text(t, s);
    lv_obj_set_style_text_font(t, btn_font_for(h), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(fg), 0);
    lv_obj_center(t);
    uiw_click(b, arg);
    return b;
}

lv_obj_t *uiw_pill_btn_ud(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                          uint32_t bg, uint32_t bd, uint32_t fg,
                          lv_event_cb_t cb, void *ud)
{
    lv_obj_t *b = uiw_box_bd(p, x, y, w, h, bg, bd, 8);
    lv_obj_t *t = lv_label_create(b);
    lv_label_set_text(t, s);
    lv_obj_set_style_text_font(t, btn_font_for(h), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(fg), 0);
    lv_obj_center(t);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(b);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

/* ---- 长按进度按钮 ----
 * 「恢复出厂设置」「重置电量」这类不可撤销操作用长按而不是点按：
 *   按下 → 左侧出现一个小进度条，hold_ms 走满才派发动作
 *   提前松手 → 进度回零，什么都不发生
 *   触发后 → 按钮文字短暂变成 done_txt，由上层定时器恢复
 * 进度条画在按钮内部左侧，文字相应右移，不需要额外浮层。 */
typedef struct {
    lv_obj_t *bar;
    lv_obj_t *lab;
    lv_timer_t *tm;
    int       ms;
    int       hold_ms;
    int       arg;
    const char *done_txt;
} hold_btn_t;

static void hold_btn_free_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    if (hb->tm) lv_timer_delete(hb->tm);
    lv_free(hb);
}

static void hold_btn_tick(lv_timer_t *t)
{
    hold_btn_t *hb = (hold_btn_t *)lv_timer_get_user_data(t);
    if (!hb) { lv_timer_delete(t); return; }
    hb->ms += 30;
    int p = hb->ms >= hb->hold_ms ? 100 : hb->ms * 100 / hb->hold_ms;
    lv_obj_set_width(hb->bar, 26 * p / 100);

    if (p >= 100) {
        lv_timer_delete(t);
        hb->tm = NULL;
        /* 先给完成反馈，再派发动作：动作可能触发整页重建，重建后这个对象就没了 */
        if (hb->lab && hb->done_txt) lv_label_set_text(hb->lab, hb->done_txt);
        uiw_act(hb->arg);
    }
}

static void hold_btn_reset(hold_btn_t *hb)
{
    if (hb->tm) { lv_timer_delete(hb->tm); hb->tm = NULL; }
    hb->ms = 0;
    if (hb->bar) lv_obj_set_width(hb->bar, 0);
}

static void hold_btn_pressed_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    hold_btn_reset(hb);
    hb->tm = lv_timer_create(hold_btn_tick, 30, hb);
}

static void hold_btn_released_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    if (hb->ms < hb->hold_ms) hold_btn_reset(hb);
}

lv_obj_t *uiw_hold_btn(lv_obj_t *p, int x, int y, int w, int h,
                       const char *txt, const char *done_txt, int hold_ms,
                       uint32_t bg, uint32_t bd, uint32_t fg, uint32_t bar_col, int arg)
{
    lv_obj_t *b = uiw_box_bd(p, x, y, w, h, bg, bd, 8);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);

    /* 进度槽固定 26×4，前景从 0 长到 26 */
    uiw_box(b, 8, (h - 4) / 2, 26, 4, 0x3A3F47, 2);
    lv_obj_t *bar = uiw_box(b, 8, (h - 4) / 2, 0, 4, bar_col, 2);

    const lv_font_t *lf = btn_font_for(h);
    lv_obj_t *lab = lv_label_create(b);
    lv_label_set_text(lab, txt);
    lv_obj_set_style_text_font(lab, lf, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(fg), 0);
    lv_obj_set_pos(lab, 42, (h - lf->line_height) / 2);

    hold_btn_t *hb = lv_malloc(sizeof(*hb));
    if (!hb) return b;
    hb->bar = bar; hb->lab = lab; hb->tm = NULL; hb->ms = 0;
    hb->hold_ms = hold_ms > 0 ? hold_ms : 1;
    hb->arg = arg; hb->done_txt = done_txt;

    /* 长按按钮也要有按下的即时反馈：光靠进度条长出来太慢 */
    uiw_make_pressable(b);
    lv_obj_add_event_cb(b, hold_btn_pressed_cb,  LV_EVENT_PRESSED,    hb);
    lv_obj_add_event_cb(b, hold_btn_released_cb, LV_EVENT_RELEASED,   hb);
    lv_obj_add_event_cb(b, hold_btn_released_cb, LV_EVENT_PRESS_LOST, hb);
    lv_obj_add_event_cb(b, hold_btn_free_cb,     LV_EVENT_DELETE,     hb);
    return b;
}

lv_obj_t *uiw_chip(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                   int active, uint32_t accent)
{
    lv_obj_t *o = uiw_box_bd(p, x, y, w, h, active ? 0x17222E : 0x16181D,
                             active ? 0x33566F : 0x262A31, 5);
    lv_obj_t *t = lv_label_create(o);
    lv_label_set_text(t, s);
    lv_obj_set_style_text_font(t, btn_font_for(h), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(active ? accent : C_T2), 0);
    lv_obj_center(t);
    return o;
}

/* ---------------- 子页骨架 ---------------- */

void uiw_row2(lv_obj_t *p, int y, const char *label, const char *val,
              uint32_t vcol, int border, const lv_font_t *vf)
{
    uiw_text(p, label, 20, y + 6, &font_12, C_T2);
    uiw_text_r(p, val, 20, y + (vf->line_height > 16 ? 3 : 6), vf, vcol);
    if (border) uiw_hline(p, 20, y + 24, 520, 0x1E2228);
}

void uiw_row2l(lv_obj_t *p, int y, const char *label, const char *val,
               uint32_t vcol, int border, const lv_font_t *vf)
{
    uiw_text(p, label, 20, y + 6, &font_12, C_T3);
    uiw_text(p, val, 92, y + (vf->line_height > 16 ? 3 : 6), vf, vcol);
    if (border) uiw_hline(p, 20, y + 24, 520, 0x1E2228);
}

void uiw_chrome(lv_obj_t *p, const char *title, const char *right, uint32_t rc)
{
    uiw_back_arrow(p);
    /* 标题用 16px 粗体：560×170 上 14px 偏小，且中文笔画在 14px 下容易糊。
     * 头部 36px 高是为了让 44px 的返回热区只向下溢 8px，不压住第一行控件。 */
    uiw_text(p, title, 48, 8, &fontb_16, C_T1);
    if (right) uiw_text_r(p, right, 14, 11, &font_12, rc);
    uiw_hline(p, 0, 36, UIW_W, 0x1C2027);
}

/* ---------------- 状态栏 ---------------- */

lv_obj_t *uiw_status_bar(lv_obj_t *p, const char *time, const char *date,
                         const char *link, int badge_state, const char *pwr,
                         int alert, int wlevel, int ovc)
{
    uiw_text(p, time, 12, 1, &fontb_16, C_T1);
    lv_obj_t *d = uiw_text(p, date, 58, 3, &font_12, C_T3);
    /* 必须先 update_layout 才能拿到 date 的实际宽度：
     * 刚创建的 label 宽度是 0，直接 get_width() 会让后面的角标压到日期上。 */
    lv_obj_update_layout(p);
    int bx = 58 + lv_obj_get_width(d) + 14;

    (void)badge_state;
    uint32_t bbg, bbd, bfg;
    /* USB 速率徽标只按链路档位着色，不能跟 WiFi 的已连接/未连接状态走：
     * 未连接/12M/1.5M 琥珀，480M 绿，5G 蓝。否则开机 WiFi 刚连上时，
     * 未连接的徽标会瞬间被刷成绿色。 */
    bool link_5g = strcmp(link, "USB 5G") == 0;
    bool link_hs = strcmp(link, "USB 480M") == 0;
    if (link_5g)               { bbg = 0x10233A; bbd = 0x2A5D9A; bfg = 0x9FD0FF; }
    else if (link_hs)          { bbg = 0x14251C; bbd = 0x24503C; bfg = 0x7FE0B0; }
    else                       { bbg = 0x241C10; bbd = 0x5C4A22; bfg = 0xF0C572; }

    /* 宽度按文字实测：8(左) + 5(点) + 5(间距) + 文字 + 9(右) */
    lv_point_t tsz;
    lv_txt_get_size(&tsz, link, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int bw = 8 + 5 + 5 + tsz.x + 9;

    uiw_box_bd(p, bx, 1, bw, 18, bbg, bbd, 6);
    uint32_t dcol = link_5g ? 0x5AAFFF : (link_hs ? C_GREEN : C_AMBER);
    uiw_dot(p, bx + 8, 7, 5, dcol);
    uiw_text(p, link, bx + 18, 3, &font_12, bfg);

    if (ovc) {
        uiw_ovc_badge(p);
    } else if (alert) {
        /* V1.7：端口电源不可由 MCU 控制，「故障」是错的措辞。
         * 这里只表达「有 1 条只读异常提示」，配色用琥珀而非红色。 */
        static const char *ALERT_TXT = "1 项异常提示";
        lv_point_t asz;
        lv_txt_get_size(&asz, ALERT_TXT, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int aw = 7 + 10 + 5 + asz.x + 9;
        int ax = 478 - aw;                      /* 右边界让出 wifi 图标 */
        uiw_box_bd(p, ax, 1, aw, 18, C_AMBER_D, C_AMBER_B, 6);
        uiw_tri(p, ax + 7, 5, 0xF0C572);
        uiw_text(p, ALERT_TXT, ax + 20, 3, &font_12, 0xF0C572);
    }

    uiw_wifi(p, 496, 3, wlevel, wlevel ? C_GREEN : 0x3C424B, 0x3C424B, 12);
    return uiw_text_r(p, pwr, 12, 2, &fontb_12, C_T1);
}

void uiw_ovc_badge(lv_obj_t *p)
{
    const char *txt = "过流保护";
    lv_point_t tsz;
    lv_txt_get_size(&tsz, txt, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int aw = 8 + 10 + 5 + tsz.x + 9;
    int ax = 478 - aw;
    uiw_box_bd(p, ax, 1, aw, 18, 0x2B1D09, 0x7A5518, 6);
    uiw_tri(p, ax + 5, 4, C_AMBER);
    /* 三角形内的感叹号：竖线 + 点，与三角轮廓同色。 */
    uiw_vline(p, ax + 10, 7, 3, C_AMBER);
    uiw_dot(p, ax + 9, 11, 2, C_AMBER);
    uiw_text(p, txt, ax + 18, 3, &font_12, C_AMBER);
}

/* ---------------- 页码点 ---------------- */

void uiw_page_dots(lv_obj_t *p, int cur, int n)
{
    /* 页码点：当前页是 18px 长条（不是圆点），其余是小点。
     * 页数由 shell 按 WOL 页是否可见动态传入（5 或 6）。 */
    if (n < 1) n = 1;
    if (cur < 0) cur = 0;
    if (cur >= n) cur = n - 1;
    int x0 = UIW_W / 2 - (n * 16) / 2;
    for (int i = 0; i < n; i++) {
        if (i == cur) uiw_box(p, x0 + i * 16, UIW_H - 6, 14, 3, C_DOT_ON, 2);
        else         uiw_box(p, x0 + i * 16 + 4, UIW_H - 5, 6, 2, C_DOT_OFF, 1);
    }
}
