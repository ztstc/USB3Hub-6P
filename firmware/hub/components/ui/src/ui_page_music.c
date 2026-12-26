/** @file ui_page_music.c @brief 可选页：电脑音乐歌词与大按钮播放控制 */
#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_actions.h"
#include "ui_music_icons.h"
#include "hostlink.h"
#include <string.h>

static lv_obj_t *s_title, *s_artist, *s_lyric, *s_next, *s_state, *s_prog_fill;
static lv_obj_t *s_play_btn;
static uint32_t s_last_seq;
static bool s_had_data;

static void set_text(lv_obj_t *o, const char *s)
{
    if (o && s) lv_label_set_text(o, s);
}

lv_obj_t *ui_page_build_music(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_last_seq = 0;
    s_had_data = false;

    lv_obj_t *card = uiw_box_bd(s, 10, 24, 540, 94, C_CARD, C_LINE, 12);
    /* 动态歌曲/歌词一律用覆盖完整中日文字符集的 font_12，避免缺字回退导致大小字混排。 */
    s_title = uiw_text(card, "等待音乐播放", 16, 8, &font_12, C_T1);
    lv_obj_set_width(s_title, 390);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_DOT);
    s_artist = uiw_text(card, "打开电脑音乐后显示歌词", 16, 26, &font_12, C_T3);
    lv_obj_set_width(s_artist, 390);
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_DOT);
    s_state = uiw_text(card, "", 468, 8, &font_12, C_T3);
    s_lyric = uiw_text(card, "暂无歌词", 16, 48, &font_12, 0x8BBDF0);
    lv_obj_set_width(s_lyric, 508);
    lv_label_set_long_mode(s_lyric, LV_LABEL_LONG_DOT);
    s_next = uiw_text(card, "", 16, 70, &font_12, C_T3);
    lv_obj_set_width(s_next, 508);
    lv_label_set_long_mode(s_next, LV_LABEL_LONG_DOT);

    uiw_box(s, 10, 122, 540, 4, C_LINE, 2);
    s_prog_fill = uiw_box(s, 10, 122, 2, 4, C_GREEN, 2);

    /* 大按钮：540px 宽内均分，触控热区约 100×34 */
    ui_music_icon_button(s, 12, 130, 96, 34, UI_MUSIC_ICON_PREV, ACT_MUSIC_PREV, 0);
    s_play_btn = ui_music_icon_button(s, 114, 130, 108, 34, UI_MUSIC_ICON_PLAY, ACT_MUSIC_PLAY, 1);
    ui_music_icon_button(s, 228, 130, 96, 34, UI_MUSIC_ICON_NEXT, ACT_MUSIC_NEXT, 0);
    ui_music_icon_button(s, 334, 130, 100, 34, UI_MUSIC_ICON_VOL_DOWN, ACT_VOL_DOWN, 0);
    ui_music_icon_button(s, 440, 130, 108, 34, UI_MUSIC_ICON_VOL_UP, ACT_VOL_UP, 0);

    ui_page_music_tick();
    return s;
}

void ui_page_music_tick(void)
{
    const hostlink_state_t *h = hostlink_state();
    if (!h) return;
    if (h->music_seq == s_last_seq && s_had_data) return;
    s_last_seq = h->music_seq;
    if (!h->music_has || !h->music_title[0]) return;
    s_had_data = true;
    set_text(s_title, h->music_title);
    set_text(s_artist, h->music_artist[0] ? h->music_artist : "未知艺术家");
    set_text(s_lyric, h->music_lyric[0] ? h->music_lyric : "暂无歌词");
    set_text(s_next, h->music_next);
    set_text(s_state, h->music_playing ? "播放中" : "已暂停");
    ui_music_icon_set(s_play_btn, h->music_playing ? UI_MUSIC_ICON_PAUSE : UI_MUSIC_ICON_PLAY);

    int w = 2 + (538 * h->music_progress) / 100;
    if (w < 2) w = 2;
    if (w > 540) w = 540;
    lv_obj_set_width(s_prog_fill, w);
}
