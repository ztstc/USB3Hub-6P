/**
 * @file ui_page_idle.c
 * @brief 待机页（P0）：时钟 / 天气 / 城市
 *
 * 版式照搬 sim/main.c 的 build_idle()，但数据全部改为真实来源：
 *   时间  ← timesync（SNTP 校时）
 *   天气  ← weather_get()（apihz 拉取，无数据时显示占位而不是假数字）
 *   城市  ← ui_state_display_city()（自动定位时显示定位城市）
 *
 * V0.13 硬规则：待机页**不放开机按钮**（避免待机屏误触），
 * 唤醒入口只在 P4 远程开机页。这里只做展示。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "timesync.h"
#include "weather_http.h"
#include "bsp_board.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include <stdio.h>
#include <math.h>
#include <string.h>

static const char *TAG = "pg_idle";

/* 星期几：tm_wday 0=周日 */
static const char *const s_weekday[7] = {
    "周日", "周一", "周二", "周三", "周四", "周五", "周六"
};

/* 待机页大时钟要**自己走字**。
 *
 * 原来只在 builder 里读一次 timesync，页面建好后时间就冻住了；
 * 而状态栏每 200ms 刷新一次 —— 于是"状态栏 21:08、待机页大钟 21:07"
 * 这种对不上的情况就会出现（用户报告的"时间有概率对不上"）。
 *
 * 这里保存 label 指针，由 ui_shell_refresh_header() 一并刷新。
 * 页面重建/删除后指针会失效，所以每次先用 lv_obj_is_valid 校验。 */
static lv_obj_t *s_clock_lbl;
static lv_obj_t *s_date_lbl;

/* fontl_62 已包含数字、冒号和 '-'，所以占位 "--:--" 也能用大钟字体，
 * 不会出现 tofu。 */
static void clock_set_text(const char *txt, bool synced)
{
    (void)synced;
    if (!s_clock_lbl || !lv_obj_is_valid(s_clock_lbl)) return;
    if (lv_obj_get_style_text_font(s_clock_lbl, 0) != &fontl_62)
        lv_obj_set_style_text_font(s_clock_lbl, &fontl_62, 0);
    lv_obj_set_y(s_clock_lbl, 28);
    if (strcmp(lv_label_get_text(s_clock_lbl), txt))
        lv_label_set_text(s_clock_lbl, txt);
}
static lv_obj_t *s_temp_lbl;
static lv_obj_t *s_weather_lbl;
static lv_obj_t *s_city_lbl;

static void idle_classic_tick(void)
{
    if (!s_clock_lbl || !lv_obj_is_valid(s_clock_lbl)) { s_clock_lbl = NULL; return; }
    if (!s_date_lbl  || !lv_obj_is_valid(s_date_lbl))  { s_date_lbl  = NULL; return; }

    struct tm tm_now;
    bool time_ok = timesync_synced() && (timesync_now(&tm_now) == ESP_OK);
    if (!time_ok) {
        static bool warned_once;
        if (!warned_once) { warned_once = true; ESP_LOGW(TAG, "tick: SNTP 未同步，显示占位"); }
        /* 编译期兜底不显示：没有真正校时就写 --:-- / --/--。
         * 注意这里**不能 return**：天气数据是独立于校时的，必须继续刷新。 */
        clock_set_text("--:--", false);
        if (strcmp(lv_label_get_text(s_date_lbl), "--/--"))
            lv_label_set_text(s_date_lbl, "--/--");
    } else {
        char tbuf[8];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        /* 诊断：只在分钟变化时打一条，确认 tick 真的在跑 */
        {
            static char last[8];
            if (strcmp(last, tbuf)) {
                snprintf(last, sizeof(last), "%s", tbuf);
                ESP_LOGI(TAG, "tick -> %s (lbl=%p)", tbuf, (void *)s_clock_lbl);
            }
        }
        clock_set_text(tbuf, true);

        char dbuf[40];
        snprintf(dbuf, sizeof(dbuf), "%d 月 %d 日 · %s",
                 tm_now.tm_mon + 1, tm_now.tm_mday, s_weekday[tm_now.tm_wday % 7]);
        lv_label_set_text(s_date_lbl, dbuf);
    }

    /* ── 天气区也要跟着刷新 ──────────────────────────────
     * 和时钟同一个毛病：原来只在 builder 里读一次 weather_get()，
     * 数据回来（日志"天气已更新"）后屏上还是"暂无数据"，
     * 用户感受就是"经常看不见天气"。
     * 每次比较文本，变了才 set_text，避免无谓重绘。 */
    if (s_temp_lbl && lv_obj_is_valid(s_temp_lbl) &&
        s_weather_lbl && lv_obj_is_valid(s_weather_lbl) &&
        s_city_lbl && lv_obj_is_valid(s_city_lbl)) {
        weather_data_t wd;
        bool has_w = weather_get(&wd) && !isnan(wd.temp_c);

        char tstr[16] = "--";
        if (has_w) snprintf(tstr, sizeof(tstr), "%.0f°", (double)wd.temp_c);
        if (strcmp(lv_label_get_text(s_temp_lbl), tstr))
            lv_label_set_text(s_temp_lbl, tstr);

        const char *wstr = has_w ? wd.weather : "暂无数据";
        if (strcmp(lv_label_get_text(s_weather_lbl), wstr))
            lv_label_set_text(s_weather_lbl, wstr);

        char cbuf[48];
        if (has_w && wd.humidity >= 0)
            snprintf(cbuf, sizeof(cbuf), "%s · %d%%", ui_state_weather_city(), wd.humidity);
        else
            snprintf(cbuf, sizeof(cbuf), "%s", ui_state_weather_city());
        if (strcmp(lv_label_get_text(s_city_lbl), cbuf))
            lv_label_set_text(s_city_lbl, cbuf);
    }
}

static lv_obj_t *idle_build_classic(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);

    /* ---- 时钟 ----
     * 62px 细体，只含数字与冒号（fontl_62 的字符集就是这么做的）。
     * 未校时时显示 "--:--"，**不要显示 00:00** —— 那会让人以为真到零点了。 */
    char tbuf[8] = "--:--";
    char dbuf[40] = "--/--";
    struct tm tm_now;
    if (timesync_synced() && timesync_now(&tm_now) == ESP_OK) {
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        snprintf(dbuf, sizeof(dbuf), "%d 月 %d 日 · %s",
                 tm_now.tm_mon + 1, tm_now.tm_mday, s_weekday[tm_now.tm_wday % 7]);
    }

    s_clock_lbl = uiw_text(s, tbuf, 43, 28, &fontl_62, 0xFFFFFF);
    s_date_lbl  = uiw_text(s, dbuf, 45, 124, &font_12, C_T3);

    uiw_vline(s, 280, 30, 112, 0x1D2128);

    /* ---- 天气 ----
     * 没有数据时：温度写 "--"，天气写"暂无数据"。
     * 绝不显示"18° 多云"这种假值 —— 屏上数字要么真，要么明确说没有。 */
    weather_data_t wd;
    bool has_w = weather_get(&wd) && !isnan(wd.temp_c);

    char tstr[16] = "--";
    if (has_w) snprintf(tstr, sizeof(tstr), "%.0f°", (double)wd.temp_c);
    s_temp_lbl    = uiw_text(s, tstr, 370, 40, &font_34, C_T1);
    s_weather_lbl = uiw_text(s, has_w ? wd.weather : "暂无数据", 370, 92, &font_14, C_T2);

    /* 城市 + 湿度。湿度缺失（-1）时不写 "%"，只写城市名。 */
    char cbuf[48];
    if (has_w && wd.humidity >= 0) {
        snprintf(cbuf, sizeof(cbuf), "%s · %d%%", ui_state_weather_city(), wd.humidity);
    } else {
        snprintf(cbuf, sizeof(cbuf), "%s", ui_state_weather_city());
    }
    s_city_lbl = uiw_text(s, cbuf, 370, 124, &font_12, C_T3);

    /* WiFi 与功率由 shell 的待机态状态栏统一画，
     * 页面内**不能再画一份**，否则会同时出现两个图标/两处功率。 */

    return s;
}

/* ======================================================================
 * 额外待机风格：1=数码管；2=自定义背景壁纸 + 时钟
 * ====================================================================== */
static int s_style;
static lv_obj_t *s_seg[4][7];
static lv_obj_t *s_d_date;
static lv_obj_t *s_d_week;
static lv_obj_t *s_d_temp;
static lv_obj_t *s_d_weather;
static int s_d_last_min = -2;
static lv_obj_t *s_w_clock;
static lv_obj_t *s_w_date;
static lv_obj_t *s_w_weather;
static uint16_t *s_wall_buf;
static lv_image_dsc_t s_wall_dsc;

/* 0..9 的七段编码：bit0=A 顶，bit1=B 右上，bit2=C 右下，
 * bit3=D 底，bit4=E 左下，bit5=F 左上，bit6=G 中。 */
static const uint8_t SEG_DIGITS[10] = {
    0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F
};

static void seg_set_color(int d, int seg, bool on)
{
    if (!s_seg[d][seg] || !lv_obj_is_valid(s_seg[d][seg])) return;
    lv_obj_set_style_bg_color(s_seg[d][seg],
                              lv_color_hex(on ? 0xFFD27A : 0x191D24), 0);
}

static void seg_set_time(bool valid, int hour, int minute)
{
    int digits[4] = { 0, 0, 0, 0 };
    if (valid) {
        digits[0] = hour / 10; digits[1] = hour % 10;
        digits[2] = minute / 10; digits[3] = minute % 10;
    }
    for (int d = 0; d < 4; d++) {
        for (int s = 0; s < 7; s++) {
            bool on = valid && ((SEG_DIGITS[digits[d]] >> s) & 1);
            seg_set_color(d, s, on);
        }
    }
}

static void idle_digital_tick(void)
{
    if (!s_d_date || !lv_obj_is_valid(s_d_date)) return;
    struct tm tm_now;
    bool ok = timesync_synced() && timesync_now(&tm_now) == ESP_OK;
    char buf[48];
    if (ok) snprintf(buf, sizeof(buf), "%d 月 %d 日", tm_now.tm_mon + 1, tm_now.tm_mday);
    else snprintf(buf, sizeof(buf), "-- 月 -- 日");
    if (strcmp(lv_label_get_text(s_d_date), buf)) lv_label_set_text(s_d_date, buf);
    if (ok) snprintf(buf, sizeof(buf), "%s", s_weekday[tm_now.tm_wday % 7]);
    else snprintf(buf, sizeof(buf), "等待联网");
    if (strcmp(lv_label_get_text(s_d_week), buf)) lv_label_set_text(s_d_week, buf);
    int cur = ok ? tm_now.tm_hour * 60 + tm_now.tm_min : -1;
    if (cur != s_d_last_min) {
        s_d_last_min = cur;
        seg_set_time(ok, tm_now.tm_hour, tm_now.tm_min);
    }
    weather_data_t wd;
    bool has_w = weather_get(&wd) && !isnan(wd.temp_c);
    if (has_w) snprintf(buf, sizeof(buf), "%.0f°", (double)wd.temp_c);
    else snprintf(buf, sizeof(buf), "--");
    if (strcmp(lv_label_get_text(s_d_temp), buf)) lv_label_set_text(s_d_temp, buf);
    if (has_w) snprintf(buf, sizeof(buf), "%s · %s", wd.weather, ui_state_weather_city());
    else snprintf(buf, sizeof(buf), "暂无天气 · %s", ui_state_weather_city());
    if (strcmp(lv_label_get_text(s_d_weather), buf)) lv_label_set_text(s_d_weather, buf);
}

static lv_obj_t *idle_build_digital(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_style = 1;
    s_clock_lbl = NULL; s_date_lbl = NULL; s_temp_lbl = NULL;
    s_weather_lbl = NULL; s_city_lbl = NULL;
    s_d_last_min = -2;
    for (int d = 0; d < 4; d++) for (int k = 0; k < 7; k++) s_seg[d][k] = NULL;

    static const int xs[4] = { 62, 122, 208, 268 };
    for (int d = 0; d < 4; d++) {
        int x = xs[d], y = 42;
        s_seg[d][0] = uiw_box(s, x + 10, y, 32, 8, 0x191D24, 3);
        s_seg[d][1] = uiw_box(s, x + 42, y + 10, 8, 35, 0x191D24, 3);
        s_seg[d][2] = uiw_box(s, x + 42, y + 54, 8, 36, 0x191D24, 3);
        s_seg[d][3] = uiw_box(s, x + 10, y + 92, 32, 8, 0x191D24, 3);
        s_seg[d][4] = uiw_box(s, x, y + 54, 8, 36, 0x191D24, 3);
        s_seg[d][5] = uiw_box(s, x, y + 10, 8, 35, 0x191D24, 3);
        s_seg[d][6] = uiw_box(s, x + 10, y + 44, 32, 8, 0x191D24, 3);
    }
    uiw_box(s, 184, 70, 6, 10, 0xFFD27A, 3);
    uiw_box(s, 184, 102, 6, 10, 0xFFD27A, 3);

    uiw_box_bd(s, 340, 26, 196, 126, C_CARD, C_LINE, 10);
    s_d_date = uiw_text(s, "12 月 23 日", 354, 39, &font_14, C_T1);
    s_d_week = uiw_text(s, "周三", 354, 66, &font_12, C_T3);
    s_d_temp = uiw_text(s, "--", 354, 84, &font_34, C_T1);
    s_d_weather = uiw_text(s, "暂无天气", 354, 126, &font_12, C_T3);
    idle_digital_tick();
    return s;
}

static bool wallpaper_load(void)
{
    const esp_partition_t *p = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
    if (!p) return false;
    uint8_t h[16];
    if (esp_partition_read(p, 0, h, sizeof(h)) != ESP_OK) return false;
    if (h[0] != 'U' || h[1] != 'B' || h[2] != 'W' || h[3] != '1') return false;
    int w = h[4] | (h[5] << 8), hi = h[6] | (h[7] << 8);
    if (w != 560 || hi != 170) return false;
    if (!s_wall_buf) {
        s_wall_buf = heap_caps_malloc(560 * 170 * 2, MALLOC_CAP_SPIRAM);
        if (!s_wall_buf) return false;
    }
    if (esp_partition_read(p, 16, s_wall_buf, 560 * 170 * 2) != ESP_OK) return false;
    memset(&s_wall_dsc, 0, sizeof(s_wall_dsc));
    s_wall_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s_wall_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    s_wall_dsc.header.w = 560;
    s_wall_dsc.header.h = 170;
    s_wall_dsc.header.stride = 560 * 2;
    s_wall_dsc.data_size = 560 * 170 * 2;
    s_wall_dsc.data = (const uint8_t *)s_wall_buf;
    return true;
}

static void idle_custom_tick(void)
{
    if (!s_w_clock || !lv_obj_is_valid(s_w_clock)) return;
    struct tm tm_now;
    bool ok = timesync_synced() && timesync_now(&tm_now) == ESP_OK;
    char buf[48];
    if (ok) snprintf(buf, sizeof(buf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    else snprintf(buf, sizeof(buf), "--:--");
    if (strcmp(lv_label_get_text(s_w_clock), buf)) lv_label_set_text(s_w_clock, buf);
    if (ok) snprintf(buf, sizeof(buf), "%d 月 %d 日 · %s",
                     tm_now.tm_mon + 1, tm_now.tm_mday, s_weekday[tm_now.tm_wday % 7]);
    else snprintf(buf, sizeof(buf), "--/--");
    if (strcmp(lv_label_get_text(s_w_date), buf)) lv_label_set_text(s_w_date, buf);
    if (s_w_weather) {
        weather_data_t wd;
        bool has_w = weather_get(&wd) && !isnan(wd.temp_c);
        if (has_w) snprintf(buf, sizeof(buf), "%.0f° %s · %s", (double)wd.temp_c,
                            wd.weather, ui_state_weather_city());
        else snprintf(buf, sizeof(buf), "%s", ui_state_weather_city());
        if (strcmp(lv_label_get_text(s_w_weather), buf)) lv_label_set_text(s_w_weather, buf);
    }
}

static lv_obj_t *idle_build_custom(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    s_style = 2;
    s_clock_lbl = NULL; s_date_lbl = NULL; s_temp_lbl = NULL;
    s_weather_lbl = NULL; s_city_lbl = NULL;
    bool has_wall = wallpaper_load();
    if (has_wall) {
        lv_obj_t *img = lv_image_create(s);
        lv_image_set_src(img, &s_wall_dsc);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    }

    /* 浅色主题：深色衬底 + 白色时钟；深色主题：浅色衬底 + 深色时钟。
     * 高不透明度衬底保证在花哨/高亮壁纸上文字依然清晰。 */
    bool dark_theme = (ui_state()->wall_theme == 1);
    uint32_t card_bg = dark_theme ? 0xF4F1EA : 0x0B0E14;
    uint32_t card_bd = dark_theme ? 0xCFC7B7 : 0x253040;
    uint32_t text_main = dark_theme ? 0x12161D : 0xFFFFFF;
    uint32_t text_soft = dark_theme ? 0x343B48 : 0xCFD8E6;
    uint32_t pill_bg = dark_theme ? 0xF4F1EA : 0x000000;
    uint32_t pill_text = dark_theme ? 0x222935 : 0xEEF2FF;

    lv_obj_t *card = uiw_box_bd(s, 24, 22, 300, 130, card_bg, card_bd, 14);
    lv_obj_set_style_bg_opa(card, dark_theme ? 238 : 228, 0);
    struct tm tm_now;
    bool ok = timesync_synced() && timesync_now(&tm_now) == ESP_OK;
    char buf[48];
    if (ok) snprintf(buf, sizeof(buf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    else snprintf(buf, sizeof(buf), "--:--");
    s_w_clock = uiw_text(s, buf, 42, 52, &fontl_62, text_main);
    if (ok) snprintf(buf, sizeof(buf), "%d 月 %d 日 · %s",
                     tm_now.tm_mon + 1, tm_now.tm_mday, s_weekday[tm_now.tm_wday % 7]);
    else snprintf(buf, sizeof(buf), "--/--");
    s_w_date = uiw_text(s, buf, 44, 128, &font_12, text_soft);

    if (has_wall) {
        lv_obj_t *pill = uiw_box_bd(s, 360, 114, 174, 30, pill_bg, card_bd, 15);
        lv_obj_set_style_bg_opa(pill, 225, 0);
        s_w_weather = uiw_text(s, "", 374, 122, &font_12, pill_text);
    } else {
        uiw_box_bd(s, 350, 30, 186, 102, C_CARD, C_LINE, 10);
        uiw_text(s, "尚未上传壁纸", 366, 44, &font_14, C_T1);
        uiw_text(s, "请在电脑端设置页上传", 366, 72, &font_12, C_T3);
        uiw_text(s, "自动适配屏幕", 366, 100, &font_12, C_T3);
        s_w_weather = NULL;
    }
    idle_custom_tick();
    return s;
}

lv_obj_t *ui_page_build_idle(lv_obj_t *parent)
{
    int style = ui_state()->idle_style;
    if (style == 1) return idle_build_digital(parent);
    if (style == 2) return idle_build_custom(parent);
    s_style = 0;
    return idle_build_classic(parent);
}

void ui_page_idle_tick(void)
{
    if (s_style == 1) idle_digital_tick();
    else if (s_style == 2) idle_custom_tick();
    else idle_classic_tick();
}
