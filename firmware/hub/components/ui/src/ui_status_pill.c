/**
 * @file ui_status_pill.c
 * @brief DeepSeek API 余额 + DSH 工作状态合并胶囊（带思考波浪高亮/状态过渡动画）
 */
#include "ui_status_pill.h"
#include "ui_widgets.h"

#include <math.h>
#include <string.h>

#define PILL_ANIM_PERIOD_MS 33u
#define PILL_TRANSITION_MS  320u
#define PILL_BREATH_MS      2800u
#define PILL_WAVE_MS        1400u

static uint32_t mix_rgb(uint32_t a, uint32_t b, int t)
{
    if (t <= 0) return a;
    if (t >= 256) return b;
    uint32_t ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    uint32_t br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    uint32_t r = ar + (int)(((int)br - (int)ar) * t) / 256;
    uint32_t g = ag + (int)(((int)bg - (int)ag) * t) / 256;
    uint32_t bl = ab + (int)(((int)bb - (int)ab) * t) / 256;
    return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (bl & 0xFF);
}

static void pill_apply_colors(UiStatusPill *p)
{
    if (!p->root || !lv_obj_is_valid(p->root)) return;
    lv_obj_set_style_text_color(p->api_text, lv_color_hex(p->api_color), 0);
    lv_obj_set_style_bg_color(p->api_dot, lv_color_hex(p->api_dot_color), 0);
    lv_obj_set_style_text_color(p->dsh_text, lv_color_hex(p->dsh_color), 0);
    lv_obj_set_style_bg_color(p->dsh_dot, lv_color_hex(p->dsh_dot_color), 0);
}

static void pill_timer_cb(lv_timer_t *timer)
{
    UiStatusPill *p = (UiStatusPill *)lv_timer_get_user_data(timer);
    if (!p || !p->root || !lv_obj_is_valid(p->root)) {
        if (p) p->timer = NULL;
        lv_timer_delete(timer);
        return;
    }
    uint32_t now = lv_tick_get();
    /* 页面被滑到离屏后 page tick 不再调用 update；若长时间未刷新就停止呼吸，
     * 避免不可见的鲸鱼/DeepSeek 胶囊仍以20fps拖住UI与刷新。重新可见时
     * update 会被调用并重新创建定时器。 */
    if (!p->transition && (now - p->last_update) > 600u) {
        p->timer = NULL;
        lv_timer_delete(timer);
        return;
    }
    uint32_t dt = now - p->last_tick;
    if (dt > 250u) dt = 250u;
    p->last_tick = now;

    if (p->transition) {
        uint32_t elapsed = now - p->trans_start;
        int t = elapsed >= PILL_TRANSITION_MS ? 256 :
                (int)(elapsed * 256u / PILL_TRANSITION_MS);
        p->api_color = mix_rgb(p->api_from, p->api_target, t);
        p->api_dot_color = mix_rgb(p->api_dot_from, p->api_dot_target, t);
        p->dsh_color = mix_rgb(p->dsh_from, p->dsh_target, t);
        p->dsh_dot_color = mix_rgb(p->dsh_dot_from, p->dsh_dot_target, t);
        int opa = 110 + 145 * t / 256;
        lv_obj_set_style_text_opa(p->api_text, (lv_opa_t)opa, 0);
        lv_obj_set_style_text_opa(p->dsh_text, (lv_opa_t)opa, 0);
        if (t >= 256) {
            p->transition = false;
            p->api_color = p->api_target;
            p->api_dot_color = p->api_dot_target;
            p->dsh_color = p->dsh_target;
            p->dsh_dot_color = p->dsh_dot_target;
            lv_obj_set_style_text_opa(p->api_text, LV_OPA_COVER, 0);
            lv_obj_set_style_text_opa(p->dsh_text, LV_OPA_COVER, 0);
        }
        pill_apply_colors(p);
    }

    int target_mix = p->working ? 256 : 0;
    if (p->work_mix < target_mix) {
        p->work_mix += (int)(dt * 256u / 420u);
        if (p->work_mix > target_mix) p->work_mix = target_mix;
    } else if (p->work_mix > target_mix) {
        p->work_mix -= (int)(dt * 256u / 320u);
        if (p->work_mix < target_mix) p->work_mix = target_mix;
    }

    /* DSH工作中：底色稳定到工作配色；高亮只作用在DSH文字上。 */
    int glow = p->work_mix;
    lv_obj_set_style_bg_color(p->root, lv_color_hex(mix_rgb(p->bg, p->work_bg_main, glow)), 0);
    lv_obj_set_style_bg_grad_color(p->root, lv_color_hex(mix_rgb(p->bg, p->work_bg_grad, glow)), 0);
    lv_obj_set_style_border_color(p->root, lv_color_hex(mix_rgb(p->border, p->work_border, glow)), 0);

    if (p->wave_clip[0]) {
        if (p->work_mix > 0) {
            /* LV_OPA_COVER=255，work_mix满值256不能直接cast成uint8(会变成0全透明) */
            lv_opa_t fade = p->work_mix >= 255 ? LV_OPA_COVER : (lv_opa_t)p->work_mix;
            uint32_t wp = now % PILL_WAVE_MS;
            int outer_w = lv_obj_get_width(p->wave_clip[0]);
            int travel = p->wave_span_w + outer_w;
            int band_x = (int)((uint64_t)wp * (uint32_t)travel / PILL_WAVE_MS) - outer_w;
            int center = band_x + outer_w / 2;
            for (int i = 0; i < 3; i++) {
                int cw = lv_obj_get_width(p->wave_clip[i]);
                int dx = center - cw / 2;          /* 相对文字左边缘 */
                lv_obj_remove_flag(p->wave_clip[i], LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_opa(p->wave_clip[i], fade, 0);
                lv_obj_set_pos(p->wave_clip[i], p->wave_text_x + dx, p->wave_text_y);
                /* 亮字副本绝对x仍对齐原文字；父窗口裁剪只露出中心带 */
                lv_obj_set_x(p->wave_txt[i], -dx);
            }
        } else {
            for (int i = 0; i < 3; i++) lv_obj_add_flag(p->wave_clip[i], LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 圆点保留很轻的明暗呼吸；文字基色稳定，由上方亮字窗口形成波浪。 */
    int breath = 0;
    if (p->work_mix > 0) {
        float phase = (float)(now % PILL_BREATH_MS) / (float)PILL_BREATH_MS;
        breath = (int)((sinf(phase * 6.2831853f - 1.5707963f) + 1.0f) * 128.0f);
        if (breath < 0) breath = 0;
        if (breath > 256) breath = 256;
    }
    if (p->working) {
        lv_obj_set_style_bg_opa(p->dsh_dot, (lv_opa_t)(155 + 100 * breath / 256), 0);
    } else if (!p->transition) {
        lv_obj_set_style_bg_opa(p->dsh_dot, LV_OPA_COVER, 0);
    }

    if (!p->working && !p->transition && p->work_mix == 0) {
        lv_obj_set_style_bg_color(p->root, lv_color_hex(p->bg), 0);
        lv_obj_set_style_bg_grad_color(p->root, lv_color_hex(p->bg), 0);
        lv_obj_set_style_border_color(p->root, lv_color_hex(p->border), 0);
        p->timer = NULL;
        lv_timer_delete(timer);
    }
}

static void pill_ensure_timer(UiStatusPill *p)
{
    if (p->timer) return;
    p->last_tick = lv_tick_get();
    p->timer = lv_timer_create(pill_timer_cb, PILL_ANIM_PERIOD_MS, p);
}

void ui_status_pill_create(UiStatusPill *p, lv_obj_t *parent, const UiStatusPillCfg *c)
{
    memset(p, 0, sizeof(*p));
    p->bg = c->bg;
    p->border = c->border;
    p->work_bg_main = c->work_bg_main;
    p->work_bg_grad = c->work_bg_grad;
    p->work_border = c->work_border;
    p->work_highlight = c->work_highlight ? c->work_highlight : 0xFFDFC2u;

    p->root = uiw_box_bd(parent, c->x, c->y, c->w, c->h, c->bg, c->border, c->radius);
    lv_obj_set_style_bg_grad_dir(p->root, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_bg_grad_color(p->root, lv_color_hex(c->bg), 0);

    /* 宽高决定紧凑/宽松布局：DSH 页 w>=210 宽松；鲸鱼页 w≈170 紧凑。 */
    bool compact = c->h <= 32;
    int dot_y = compact ? 12 : 16;
    int text_y = compact ? 7 : 11;
    int sep_y = compact ? 7 : 10;
    int sep_h = compact ? 16 : 18;
    int api_dot_x = compact ? 12 : 14;
    int api_text_x = compact ? 23 : 25;
    int sep_x = compact ? 80 : 103;
    int dsh_dot_x = compact ? 91 : 114;
    int dsh_text_x = compact ? 102 : 126;

    p->api_dot = uiw_dot(p->root, api_dot_x, dot_y, 6, C_IDLE);
    p->api_text = uiw_text(p->root, "未连接", api_text_x, text_y, &font_12, C_T3);
    p->sep = uiw_box(p->root, sep_x, sep_y, 1, sep_h, c->sep, 0);
    p->dsh_dot = uiw_dot(p->root, dsh_dot_x, dot_y, 6, C_IDLE);
    p->dsh_text = uiw_text(p->root, "DSH 离线", dsh_text_x, text_y, &font_12, C_T3);

    /* 文字波浪高亮：三个不同宽度的亮字窗口同心扫过 DSH 文本。
     * 每个窗口里是一份同字体/同位置的白亮文字副本，父窗口裁剪只露出
     * 中间一段 → 基色文字上出现移动的亮字波峰，而不是整个胶囊变亮。 */
    p->wave_text_x = dsh_text_x;
    p->wave_text_y = text_y;
    p->wave_span_w = c->w - dsh_text_x - 8;
    if (p->wave_span_w < 24) p->wave_span_w = 24;
    static const int wave_w_pct[3] = { 62, 36, 18 };
    static const lv_opa_t wave_t_opa[3] = { 105, 185, LV_OPA_COVER };
    for (int i = 0; i < 3; i++) {
        int cw = p->wave_span_w * wave_w_pct[i] / 100;
        if (cw < 6) cw = 6;
        lv_obj_t *clip = lv_obj_create(p->root);
        p->wave_clip[i] = clip;
        lv_obj_set_pos(clip, dsh_text_x - cw, text_y);
        lv_obj_set_size(clip, cw, 20);
        lv_obj_set_style_bg_opa(clip, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(clip, 0, 0);
        lv_obj_set_style_radius(clip, 0, 0);
        lv_obj_set_style_pad_all(clip, 0, 0);
        lv_obj_remove_flag(clip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(clip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(clip, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        lv_obj_set_scrollbar_mode(clip, LV_SCROLLBAR_MODE_OFF);
        lv_obj_add_flag(clip, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *wt = uiw_text(clip, "DSH 离线", -dsh_text_x, 0,
                                &font_12, p->work_highlight);
        lv_obj_set_style_text_opa(wt, wave_t_opa[i], 0);
        lv_obj_remove_flag(wt, LV_OBJ_FLAG_CLICKABLE);
        p->wave_txt[i] = wt;
    }
}

void ui_status_pill_update(UiStatusPill *p, const char *api_text, uint32_t api_color,
                           uint32_t api_dot_color, const char *dsh_text, uint32_t dsh_color,
                           uint32_t dsh_dot_color, bool working)
{
    if (!p->root || !lv_obj_is_valid(p->root)) return;
    p->last_update = lv_tick_get();
    bool changed = false;
    if (strcmp(lv_label_get_text(p->api_text), api_text) != 0) {
        lv_label_set_text(p->api_text, api_text);
        changed = true;
    }
    if (strcmp(lv_label_get_text(p->dsh_text), dsh_text) != 0) {
        lv_label_set_text(p->dsh_text, dsh_text);
        for (int i = 0; i < 3; i++) {
            if (p->wave_txt[i]) lv_label_set_text(p->wave_txt[i], dsh_text);
        }
        changed = true;
    }
    if (api_color != p->api_target || api_dot_color != p->api_dot_target ||
        dsh_color != p->dsh_target || dsh_dot_color != p->dsh_dot_target ||
        working != p->working) {
        changed = true;
    }
    if (changed) {
        p->api_from = p->api_color;
        p->api_dot_from = p->api_dot_color;
        p->dsh_from = p->dsh_color;
        p->dsh_dot_from = p->dsh_dot_color;
        p->api_target = api_color;
        p->api_dot_target = api_dot_color;
        p->dsh_target = dsh_color;
        p->dsh_dot_target = dsh_dot_color;
        if (p->api_color == 0) {
            /* 首次刷新不淡入，直接显示当前状态 */
            p->api_color = api_color;
            p->api_dot_color = api_dot_color;
            p->dsh_color = dsh_color;
            p->dsh_dot_color = dsh_dot_color;
            p->working = working;
            p->transition = false;
            pill_apply_colors(p);
        } else {
            p->trans_start = lv_tick_get();
            p->transition = true;
            p->working = working;
        }
    }
    if (!p->timer && (p->working || p->transition || p->work_mix > 0)) pill_ensure_timer(p);
}

void ui_status_pill_destroy(UiStatusPill *p)
{
    if (p->timer) {
        lv_timer_delete(p->timer);
        p->timer = NULL;
    }
    memset(p, 0, sizeof(*p));
}
