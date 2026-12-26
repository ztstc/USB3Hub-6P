#pragma once

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

/* 合并后的余额/DSH 状态胶囊：一个胶囊同时容纳 API 状态和 DSH 状态，避免两枚
 * 胶囊堆叠错位；DSH 工作中时做智能体思考式文字波浪高亮（亮字窗口扫过），
 * 状态切换做颜色/透明度过渡。 */
typedef struct {
    int x, y, w, h, radius;
    uint32_t bg, border, sep;
    uint32_t work_bg_main, work_bg_grad, work_border;
    uint32_t work_highlight;     /* 波浪高亮色；0则用默认暖白色 */
} UiStatusPillCfg;

typedef struct {
    lv_obj_t *root;
    lv_obj_t *api_dot, *api_text, *dsh_dot, *dsh_text, *sep;
    lv_obj_t *wave_clip[3], *wave_txt[3];
    int wave_text_x, wave_text_y, wave_span_w;
    lv_timer_t *timer;
    uint32_t bg, border, work_bg_main, work_bg_grad, work_border, work_highlight;

    uint32_t api_color, api_dot_color, dsh_color, dsh_dot_color;
    uint32_t api_from, api_dot_from, dsh_from, dsh_dot_from;
    uint32_t api_target, api_dot_target, dsh_target, dsh_dot_target;
    uint32_t trans_start, last_tick;
    uint32_t last_update;
    int work_mix;               /* 0..256 */
    bool working;
    bool transition;
} UiStatusPill;

void ui_status_pill_create(UiStatusPill *p, lv_obj_t *parent, const UiStatusPillCfg *cfg);
void ui_status_pill_update(UiStatusPill *p, const char *api_text, uint32_t api_color,
                           uint32_t api_dot_color, const char *dsh_text, uint32_t dsh_color,
                           uint32_t dsh_dot_color, bool working);
void ui_status_pill_destroy(UiStatusPill *p);
