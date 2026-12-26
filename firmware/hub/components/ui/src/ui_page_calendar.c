/**
 * @file ui_page_calendar.c
 * @brief 可选主页面：月历
 */
#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "timesync.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "pg_cal";
static int s_last_yday = -1;

static int days_in_month(int y, int m)
{
    static const int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return d[(m - 1) % 12];
}

static int first_weekday(int y, int m)
{
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = y - 1900;
    t.tm_mon = m - 1;
    t.tm_mday = 1;
    t.tm_hour = 12;
    mktime(&t);
    return t.tm_wday;
}

lv_obj_t *ui_page_build_calendar(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    struct tm tm_now;
    bool ok = timesync_synced() && timesync_now(&tm_now) == ESP_OK;
    int y = ok ? tm_now.tm_year + 1900 : 2026;
    int m = ok ? tm_now.tm_mon + 1 : 1;
    int day = ok ? tm_now.tm_mday : 0;
    s_last_yday = ok ? (tm_now.tm_year * 400 + tm_now.tm_mon * 32 + tm_now.tm_mday) : -1;

    /* 左侧：今天 */
    uiw_box_bd(s, 24, 26, 204, 126, C_CARD, C_LINE, 10);
    char buf[48];
    if (ok) snprintf(buf, sizeof(buf), "%d 年 %d 月", y, m);
    else snprintf(buf, sizeof(buf), "等待联网");
    uiw_text(s, buf, 42, 38, &font_14, C_T2);
    if (ok) snprintf(buf, sizeof(buf), "%d", day);
    else snprintf(buf, sizeof(buf), "--");
    /* fontb_34 只含数字/冒号，未校时用 "--" 会渲染成 tofu；
     * 未校时切到含 '-' 的 font_34。 */
    uiw_text(s, buf, ok ? 42 : 46, 60, ok ? &fontb_34 : &font_34, C_T1);
    static const char *const wd[7] = { "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六" };
    uiw_text(s, ok ? wd[tm_now.tm_wday % 7] : "等待联网", 42, 118, &font_12, C_T3);
    if (ok) uiw_dot(s, 198, 130, 6, C_AMBER);

    /* 右侧：月历网格 */
    uiw_box_bd(s, 238, 26, 298, 126, C_CARD, C_LINE, 10);
    static const char *const wshort[7] = { "日", "一", "二", "三", "四", "五", "六" };
    for (int c = 0; c < 7; c++) {
        uiw_text_c(s, wshort[c], 248 + c * 40, 32, 40, 12, &font_12, C_T3);
    }
    int first = first_weekday(y, m);
    int total = days_in_month(y, m);
    for (int d = 1; d <= total; d++) {
        int idx = first + d - 1;
        int col = idx % 7;
        int row = idx / 7;
        int x = 248 + col * 40;
        int yy = 50 + row * 16;
        if (yy + 12 > 148) break;
        bool today = ok && d == day;
        if (today) uiw_box(s, x + 4, yy, 32, 14, 0x3A2A14, 4);
        char db[16];
        snprintf(db, sizeof(db), "%d", d);
        uiw_text_c(s, db, x, yy, 40, 12, &font_12, today ? 0xF0C572 : (col == 0 || col == 6 ? C_T3 : C_T2));
    }
    return s;
}

void ui_page_calendar_tick(void)
{
    struct tm tm_now;
    int yday = -1;
    if (timesync_synced() && timesync_now(&tm_now) == ESP_OK)
        yday = tm_now.tm_year * 400 + tm_now.tm_mon * 32 + tm_now.tm_mday;
    if (yday != s_last_yday) {
        s_last_yday = yday;
        if (ui_shell_cur_page() == UI_PG_CALENDAR && !ui_shell_in_sub())
            ui_shell_rebuild_page(UI_PG_CALENDAR);
    }
}
