#include "ui_music_icons.h"
#include "ui_widgets.h"
#include "ui_actions.h"

static void tri(lv_layer_t *layer, int x1, int y1, int x2, int y2, int x3, int y3, uint32_t col)
{
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = lv_color_hex(col);
    d.p[0].x = x1; d.p[0].y = y1;
    d.p[1].x = x2; d.p[1].y = y2;
    d.p[2].x = x3; d.p[2].y = y3;
    lv_draw_triangle(layer, &d);
}

static void rect(lv_layer_t *layer, int x1, int y1, int x2, int y2, uint32_t col)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_COVER;
    d.bg_color = lv_color_hex(col);
    d.border_width = 0;
    d.radius = 1;
    lv_area_t a = { .x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2 };
    lv_draw_rect(layer, &d, &a);
}

static void icon_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    int icon = (int)(intptr_t)lv_obj_get_user_data(obj);
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int cx = (a.x1 + a.x2) / 2;
    int cy = (a.y1 + a.y2) / 2;
    uint32_t col = 0xECEEF1;
    switch (icon) {
    case UI_MUSIC_ICON_PREV:
        rect(layer, cx - 17, cy - 9, cx - 13, cy + 9, col);
        tri(layer, cx - 12, cy, cx - 2, cy - 9, cx - 2, cy + 9, col);
        tri(layer, cx, cy, cx + 10, cy - 9, cx + 10, cy + 9, col);
        break;
    case UI_MUSIC_ICON_NEXT:
        rect(layer, cx + 13, cy - 9, cx + 17, cy + 9, col);
        tri(layer, cx + 12, cy, cx + 2, cy - 9, cx + 2, cy + 9, col);
        tri(layer, cx, cy, cx - 10, cy - 9, cx - 10, cy + 9, col);
        break;
    case UI_MUSIC_ICON_PLAY:
        tri(layer, cx - 7, cy - 10, cx - 7, cy + 10, cx + 10, cy, col);
        break;
    case UI_MUSIC_ICON_PAUSE:
        rect(layer, cx - 8, cy - 10, cx - 3, cy + 10, col);
        rect(layer, cx + 3, cy - 10, cx + 8, cy + 10, col);
        break;
    case UI_MUSIC_ICON_VOL_UP:
    case UI_MUSIC_ICON_VOL_DOWN:
        /* 纯加号/减号：不画喇叭三角，避免看起来像多了一个箭头。 */
        rect(layer, cx - 9, cy - 1, cx + 9, cy + 1, col);
        if (icon == UI_MUSIC_ICON_VOL_UP)
            rect(layer, cx - 1, cy - 9, cx + 1, cy + 9, col);
        break;
    default: break;
    }
}

static void icon_click_cb(lv_event_t *e)
{
    int arg = (int)(intptr_t)lv_event_get_user_data(e);
    ui_do_act(arg, 0);
}

lv_obj_t *ui_music_icon_button(lv_obj_t *parent, int x, int y, int w, int h,
                               int icon, int arg, int accent)
{
    lv_obj_t *btn = lv_obj_create(parent);
    lv_obj_remove_style_all(btn);
    lv_obj_set_pos(btn, x, y);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(accent ? 0x1D3D66 : C_CARD), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(accent ? 0x3B6BA8 : C_LINE), 0);
    lv_obj_set_style_border_width(btn, 1, 0);
    lv_obj_set_style_radius(btn, 9, 0);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_user_data(btn, (void *)(intptr_t)icon);
    lv_obj_add_event_cb(btn, icon_draw_cb, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(btn, icon_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
    return btn;
}

void ui_music_icon_set(lv_obj_t *btn, int icon)
{
    if (!btn) return;
    lv_obj_set_user_data(btn, (void *)(intptr_t)icon);
    lv_obj_invalidate(btn);
}
