/** @file ui_page_spectrum.c @brief 可选页：电脑音乐动态频谱 + 大按钮播放控制 */
#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_actions.h"
#include "ui_music_icons.h"
#include "hostlink.h"
#include <string.h>

#define SPEC_BARS 24
static lv_obj_t *s_title, *s_artist, *s_prog_fill;
static lv_obj_t *s_play_btn;
static lv_obj_t *s_bars[SPEC_BARS];
static lv_obj_t *s_peaks[SPEC_BARS];
static int s_peak[SPEC_BARS];
static uint32_t s_last_seq;
static bool s_had_data;

static void set_text(lv_obj_t *o, const char *s)
{
    if (o && s) lv_label_set_text(o, s);
}

lv_obj_t *ui_page_build_spectrum(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_last_seq = 0;
    s_had_data = false;
    for (int i = 0; i < SPEC_BARS; i++) s_bars[i] = NULL;
    for (int i = 0; i < SPEC_BARS; i++) { s_peaks[i] = NULL; s_peak[i] = 0; }

    s_title = uiw_text(s, "等待音乐播放", 14, 28, &font_12, C_T1);
    lv_obj_set_width(s_title, 310);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    s_artist = uiw_text(s, "", 330, 28, &font_12, C_T3);
    lv_obj_set_width(s_artist, 216);
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_DOT);

    lv_obj_t *sc = uiw_box_bd(s, 10, 46, 540, 72, C_CARD, C_LINE, 12);
    uiw_box(sc, 20, 22, 500, 1, 0x20242B, 0);
    uiw_box(sc, 20, 42, 500, 1, 0x20242B, 0);
    for (int i = 0; i < SPEC_BARS; i++) {
        s_bars[i] = uiw_box(sc, 33 + i * 20, 63, 14, 3, 0x4A7BE8, 0);
        s_peaks[i] = uiw_box(sc, 33 + i * 20, 55, 14, 3, 0xBFE6FF, 0);
    }
    uiw_box(s, 10, 123, 540, 4, C_LINE, 2);
    s_prog_fill = uiw_box(s, 10, 123, 2, 4, C_GREEN, 2);

    ui_music_icon_button(s, 12, 130, 96, 34, UI_MUSIC_ICON_PREV, ACT_MUSIC_PREV, 0);
    s_play_btn = ui_music_icon_button(s, 114, 130, 108, 34, UI_MUSIC_ICON_PLAY, ACT_MUSIC_PLAY, 1);
    ui_music_icon_button(s, 228, 130, 96, 34, UI_MUSIC_ICON_NEXT, ACT_MUSIC_NEXT, 0);
    ui_music_icon_button(s, 334, 130, 100, 34, UI_MUSIC_ICON_VOL_DOWN, ACT_VOL_DOWN, 0);
    ui_music_icon_button(s, 440, 130, 108, 34, UI_MUSIC_ICON_VOL_UP, ACT_VOL_UP, 0);

    ui_page_spectrum_tick();
    return s;
}

void ui_page_spectrum_tick(void)
{
    const hostlink_state_t *h = hostlink_state();
    if (!h) return;
    if (h->music_seq == s_last_seq && s_had_data) return;
    s_last_seq = h->music_seq;
    if (!h->music_has || !h->music_title[0]) return;
    s_had_data = true;
    set_text(s_title, h->music_title);
    set_text(s_artist, h->music_artist[0] ? h->music_artist : "");
    ui_music_icon_set(s_play_btn, h->music_playing ? UI_MUSIC_ICON_PAUSE : UI_MUSIC_ICON_PLAY);
    int w = 2 + (538 * h->music_progress) / 100;
    if (w < 2) w = 2;
    if (w > 540) w = 540;
    lv_obj_set_width(s_prog_fill, w);
    for (int i = 0; i < SPEC_BARS; i++) {
        if (!s_bars[i]) continue;
        int v = h->music_spec[i];
        int bh = 3 + (v * 58) / 100;
        lv_obj_set_height(s_bars[i], bh);
        lv_obj_set_y(s_bars[i], 64 - bh);
        uint32_t col = v < 30 ? 0x3B82F6 : (v < 60 ? 0x7C5CFC : (v < 80 ? 0xF45DAD : 0xFFB74D));
        lv_obj_set_style_bg_color(s_bars[i], lv_color_hex(col), 0);
        if (v > s_peak[i]) s_peak[i] = v;
        else if (s_peak[i] > 0) s_peak[i] -= 2;
        int ph = 3 + (s_peak[i] * 58) / 100;
        lv_obj_set_y(s_peaks[i], 61 - ph);
    }
}
