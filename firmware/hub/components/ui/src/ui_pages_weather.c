/**
 * @file ui_pages_weather.c
 * @brief 天气位置 / 选择城市 子页
 *
 * 版式照搬 sim/main.c 的 build_weather() / build_city()。
 *
 * 城市页的关键行为（用户明确要求）：
 *   · 点省份**不跳回顶部**（原地重建 + 恢复滚动位置）
 *   · 选好城市**不自动返回**（用户可能还要接着挑）
 *
 * 滚动位置保留：城市页左栏是可滚动容器，重建时记录下来在下次 build 时恢复。
 * 必须 update_layout 后再 scroll_to_y —— 新容器内容高度还是 0 时，scroll 会被忽略。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "ui_shell.h"

#include "weather_http.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_weather";

/* 城市页的左栏容器句柄 + 待恢复的滚动位置 */
static lv_obj_t *s_city_list;
static int32_t   s_city_keep_scroll;
/* 当前选中的省份（与 ui_state 分开：这是"正在翻看"的状态，
 * 不是持久偏好；离开页面就重置） */
static int s_prov_idx = 3;          /* 默认广东省，与模拟器一致 */
static int s_just_picked = -1;      /* 刚点过的城市下标，用于确认反馈 */

void ui_city_set_prov(int idx)
{
    if (idx >= 0 && idx < ui_state_region_count()) {
        s_prov_idx = idx;
        s_just_picked = -1;
    }
}

/** 每次从天气位置页进入选择城市时调用：按当前城市定位省份并清掉旧滚动。 */
void ui_city_open_sync(void)
{
    const char *cur = ui_state_city();
    for (int p = 0; p < ui_state_region_count(); p++) {
        const char *const *cities = ui_state_cities_of(p);
        for (int i = 0; i < UI_MAX_CITY_OF_REGION; i++) {
            const char *nm = cities[i];
            if (nm && nm[0] && strcmp(nm, cur) == 0) {
                s_prov_idx = p;
                s_just_picked = -1;
                s_city_keep_scroll = 0;
                return;
            }
        }
    }
    s_just_picked = -1;
    s_city_keep_scroll = 0;
}

bool ui_city_pick(int idx)
{
    const char *const *cities = ui_state_cities_of(s_prov_idx);
    if (idx < 0 || idx >= UI_MAX_CITY_OF_REGION) return false;
    const char *nm = cities[idx];
    /* 二维数组只显式列前几项时，其余是**零初始化的 NULL**，不是空串。
     * 直接 nm[0] 会崩，必须两个都判。 */
    if (!nm || !nm[0]) return false;

    ui_state_set_city(nm);
    s_just_picked = idx;
    return true;
}

/* ============================================================
 * 天气位置
 * ============================================================ */

static void ipauto_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    ui_do_act(ACT_TOGGLE_IPAUTO, 0);
}

static void citypage_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    ui_do_act(ACT_OPEN_CITY, 0);
}

lv_obj_t *ui_page_build_weather(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    ui_state_t *st = ui_state();
    uiw_chrome(s, "天气位置", NULL, 0);

    /* ---- 第一行：自动定位开关（整行 532×44 可点） ---- */
    lv_obj_t *r1 = uiw_box_bd(s, 14, 44, 532, 44, C_CARD, C_LINE, 8);
    uiw_text(r1, "自动定位", 16, 12, &font_14, C_T1);

    if (st->ip_auto) {
        /* 开着自动定位时，把"定位到哪儿"直接写出来 ——
         * 只说"开启"，用户没法确认它到底定到了哪个城市。 */
        ip_loc_t loc;
        char lbuf[48];
        if (weather_get_location(&loc) && loc.shi[0]) {
            snprintf(lbuf, sizeof(lbuf), "开启 · 已定位到 %s", loc.shi);
        } else {
            snprintf(lbuf, sizeof(lbuf), "开启 · 正在定位…");
        }
        uiw_text(r1, lbuf, 92, 14, &font_12, 0x7FE0B0);
    } else {
        uiw_text(r1, "关闭", 92, 14, &font_12, C_T3);
    }
    uiw_switch(r1, 482, 13, st->ip_auto, C_GREEN);

    lv_obj_add_flag(r1, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(r1);          /* 整行按压反馈 */
    lv_obj_add_event_cb(r1, ipauto_cb, LV_EVENT_CLICKED, NULL);

    /* ---- 第二行：选择城市（整行 532×44 可点，含右侧 chevron） ---- */
    lv_obj_t *r2 = uiw_box_bd(s, 14, 96, 532, 44, C_CARD, C_LINE, 8);
    uiw_text(r2, "选择城市", 16, 12, &font_14, C_T1);
    uiw_text(r2, ui_state_weather_city(), 92, 14, &font_12, 0x7FE0B0);
    uiw_chevron(r2, 506, 17, 0x5A616B);
    lv_obj_add_flag(r2, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(r2);          /* 整行按压反馈 */
    lv_obj_add_event_cb(r2, citypage_cb, LV_EVENT_CLICKED, NULL);


    /* ---- 第三行：天气数据状态 ----
     * 把"数据是多久以前拉的"写出来。用户能据此判断是否需要等一会儿，
     * 而不是盯着一个不知道新不新的数字。 */
    uiw_text(s, "天气数据", 14, 150, &font_12, C_T2);
    {
        weather_data_t wd;
        int age = weather_age_sec();
        /* 96：天气词最多 40 B（"晴转多云"等）+ " · xx 分钟前" 约 20 B，48 会被 -O2 的 format-truncation 判定为可能截断。 */
        char tb[96];
        if (weather_get(&wd) && age >= 0) {
            if (age < 120) snprintf(tb, sizeof(tb), "%s · 刚刚更新", wd.weather);
            else if (age < 3600) snprintf(tb, sizeof(tb), "%s · %d 分钟前", wd.weather, age / 60);
            else snprintf(tb, sizeof(tb), "%s · %d 小时前", wd.weather, age / 3600);
            uiw_text(s, tb, 76, 150, &font_12, C_T3);
        } else {
    uiw_text(s, "暂无数据 · 请检查天气设置", 76, 150, &font_12, 0xF0C572);
        }
    }

    /* 用户要求去掉这行提示（配网页地址属于实现细节，不该上屏）。 */
    return s;
}

/* ============================================================
 * 选择城市
 * ============================================================ */

static void prov_row_cb(lv_event_t *e)
{
    ui_do_act(ACT_PICK_PROV, (int)(intptr_t)lv_event_get_user_data(e));
}

static void city_cell_cb(lv_event_t *e)
{
    ui_do_act(ACT_PICK_CITY, (int)(intptr_t)lv_event_get_user_data(e));
}

lv_obj_t *ui_page_build_city(void)
{
    lv_obj_t *s = uiw_screen(NULL);

    char hd[32];
    snprintf(hd, sizeof(hd), "当前 %s", ui_state_city());
    uiw_chrome(s, "选择城市", hd, 0x7FE0B0);

    /* ---- 左栏：分类目录（直辖市 / 浙江省 / …） ----
     * 行高从 21 提到 44：原尺寸下省份行只有 21px，手指点"浙江省"
     * 很容易落到隔壁行。可视 3 行，其余靠滚动。 */
    lv_obj_t *pl = lv_obj_create(s);
    lv_obj_set_pos(pl, 12, 36);
    lv_obj_set_size(pl, 120, 132);
    lv_obj_set_style_bg_color(pl, lv_color_hex(0x14161A), 0);
    lv_obj_set_style_bg_opa(pl, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pl, 0, 0);
    lv_obj_set_style_radius(pl, 6, 0);
    lv_obj_set_style_pad_all(pl, 2, 0);
    lv_obj_set_style_pad_row(pl, 1, 0);
    lv_obj_set_flex_flow(pl, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(pl, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(pl, LV_SCROLLBAR_MODE_AUTO);
    /* 打标记：ui_shell 进入子页时会递归关掉滚动，
     * 这个列表必须豁免，否则"选择省份"滚不动（真实踩过的 bug）。 */
    lv_obj_add_flag(pl, UI_FLAG_KEEP_SCROLL);
    /* 惯性 + 弹性：手机上翻列表的手感 */
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLL_ELASTIC);
    s_city_list = pl;

    for (int i = 0; i < ui_state_region_count(); i++) {
        int on = (i == s_prov_idx);
        lv_obj_t *row = uiw_box_bd(pl, 0, 0, 116, 44,
                                   on ? 0x1B2A24 : 0x14161A,
                                   on ? 0x2B5C46 : 0x14161A, 6);
        lv_obj_set_width(row, 116);
        /* 行对象不能抢滚动手势，否则手指在行上滑时列表纹丝不动 */
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);

        uiw_text(row, ui_state_region_name(i), 10, 13, &font_14, on ? 0x7FE0B0 : C_T2);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, prov_row_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* ---- 右栏：所选分类下的城市（3 列 × 44px 高，可滚动） ----
     * 每格从 120×24 提到 130×44，城市名之间不会再"点到隔壁"。 */
    lv_obj_t *cg = lv_obj_create(s);
    lv_obj_set_pos(cg, 146, 36);
    lv_obj_set_size(cg, 402, 132);
    lv_obj_set_style_bg_opa(cg, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cg, 0, 0);
    lv_obj_set_style_radius(cg, 0, 0);
    lv_obj_set_style_pad_all(cg, 0, 0);
    lv_obj_set_style_pad_row(cg, 2, 0);
    lv_obj_set_style_pad_column(cg, 6, 0);
    lv_obj_set_flex_flow(cg, LV_FLEX_FLOW_ROW_WRAP);
    lv_obj_add_flag(cg, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(cg, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(cg, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(cg, UI_FLAG_KEEP_SCROLL);

    const char *const *cities = ui_state_cities_of(s_prov_idx);
    lv_obj_t *selected_city_obj = NULL;
    for (int i = 0; i < UI_MAX_CITY_OF_REGION; i++) {
        const char *nm = cities[i];
        if (!nm || !nm[0]) continue;

        int on = (strcmp(ui_state_city(), nm) == 0);
        int just = (i == s_just_picked);

        uint32_t bg = on ? 0x1B2A24 : C_CARD;
        uint32_t bd = on ? 0x2B5C46 : C_LINE;
        uint32_t fg = on ? 0x7FE0B0 : C_T2;
        if (just) { bg = 0x17301F; bd = 0x3E7A55; fg = 0x9AF0C0; }

        lv_obj_t *c = uiw_box_bd(cg, 0, 0, 130, 44, bg, bd, 6);
        uiw_text_c(c, nm, 0, 13, 130, 18, &font_14, fg);
        if (on) selected_city_obj = c;
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        uiw_make_pressable(c);
        lv_obj_add_event_cb(c, city_cell_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* 恢复上次的滚动位置（点省份后重建时不跳回顶部）。
     * ⚠ 必须先 update_layout：新容器刚建好时内容高度还是 0，
     * 此时 scroll_to_y 会被当成"没有可滚范围"而忽略。 */
    if (s_city_keep_scroll > 0) {
        lv_obj_update_layout(pl);
        lv_obj_scroll_to_y(pl, s_city_keep_scroll, LV_ANIM_OFF);
        s_city_keep_scroll = 0;
    } else {
        /* 首次打开（或刚切到城市页）：把当前省份滚到可见区，
         * 否则左边停在"直辖市/浙江省"，右边却显示广东省的城市，
         * 用户看不出当前选的是哪个省。 */
        lv_obj_update_layout(pl);
        int y = s_prov_idx * 45 - 44;
        if (y < 0) y = 0;
        lv_obj_scroll_to_y(pl, y, LV_ANIM_OFF);
    }
    if (selected_city_obj) {
        lv_obj_update_layout(cg);
        lv_obj_scroll_to_view(selected_city_obj, LV_ANIM_OFF);
    }

    /* 底部提示取消：44px 行高后 36..168 已经被列表占满；
     * "点一下即保存"改为在选中格的高亮态上体现，不再占一行字。 */
    return s;
}

/* 供 ui_shell_rebuild_sub() 在销毁前记录滚动位置 */
int32_t ui_city_scroll_y(void)
{
    return s_city_list ? lv_obj_get_scroll_y(s_city_list) : 0;
}

void ui_city_save_scroll(void)
{
    if (s_city_list) s_city_keep_scroll = lv_obj_get_scroll_y(s_city_list);
}
