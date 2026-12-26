#pragma once
#include "lvgl.h"

typedef enum {
    UI_MUSIC_ICON_PREV = 0,
    UI_MUSIC_ICON_NEXT,
    UI_MUSIC_ICON_PLAY,
    UI_MUSIC_ICON_PAUSE,
    UI_MUSIC_ICON_VOL_UP,
    UI_MUSIC_ICON_VOL_DOWN,
} ui_music_icon_t;

/* 自绘矢量图标按钮：背景/边框仍是 LVGL 对象，图形在 DRAW_MAIN_END 里用
 * LVGL 的三角形/矩形绘制 API 画，不依赖文字字体，不会出现缺字或大小字回退。 */
lv_obj_t *ui_music_icon_button(lv_obj_t *parent, int x, int y, int w, int h,
                               int icon, int arg, int accent);
void ui_music_icon_set(lv_obj_t *btn, int icon);
