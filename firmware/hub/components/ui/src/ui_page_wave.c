/**
 * @file ui_page_wave.c
 * @brief 波形页（P2）：双模式 + 真实历史曲线
 *
 * **版式与 sim/main.c 的 build_wave() 逐项对齐**：
 *   图表区     CH_X=12, CH_Y=32, CH_W=414, CH_H=120，轴列宽 AXIS_W=42
 *   点击图表   切换 电流/电压 ↔ 速率（不再单独占按钮）
 *   长按图表   电流/电压模式下重置当前端口电量
 *   右侧竖排   端口 3/6（循环）110×44 at y=32，下面三行读数
 *   底部不再单独放读数条，省出的高度给波形图
 *
 * 数据全部真实：
 *   · 电流 / 电压 / 上下传速率 ← bsp_hist_copy() / bsp_hist_copy_rates()（5Hz × 120 点 = 24 秒）
 *   · 瞬时值 / 累计电量 / 链路速率 ← bsp_board_state() / bsp_power_charge_mah()
 *
 * 关键行为（用户明确要求）：
 *   · 换端口**保持**当前曲线模式
 *   · 只有速率可用时才给「点击切换」入口
 *   · 传感器失联的口不画曲线（历史里是 NAN，曲线自然断开）
 *
 * 为什么用 lv_chart 而不是自绘折线：模拟器用的就是 lv_chart（带网格、自动裁切）。
 * 自绘拿不到网格，也容易在越界点画到框外。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "bsp_board.h"
#include "bsp_hub.h"
#include "bsp_mon_hist.h"
#include "bsp_power.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

static const char *TAG = "pg_wave";

/* ---------------- 几何（与模拟器一致） ---------------- */
#define CH_X      12
#define CH_Y      26
/* 状态栏上移、页码点下移后，把空出的高度全部给波形图：
 *   y=26..152，共 126px；页码点在 y=164..167，不重叠。 */
#define CH_W      414
#define CH_H      126
#define ROW_X     438
#define ROW_Y0    77
#define ROW_DY    22
/* 刻度列必须容得下最长的刻度串（"500M" 约 30px）+ 左右留白。
 * 34px 时 500M 会溢出到框外，所以是 42。 */
#define AXIS_W    42
/* 屏幕横向只显示最近60个原始5Hz点(12秒)。历史仍保留120点(24秒)用于
 * 自动量程/峰值判断；不给数据做任何平均或重采样，视觉形状不随平移变化。
 * 60点下点距约6px，chart.x能产生7个整数位置/200ms → 可覆盖30fps平滑插值；
 * 120点时点距只有3px，最多4个位置(约20fps)会看起来一顿一顿。 */
#define WAVE_DISPLAY_POINTS 60

/* ---------------- 量程档位（照搬模拟器） ---------------- */
static const int CUR_STEPS_MA[]   = { 1000, 1500, 2000, 5000 };
static const int VOLT_LO_MV[]     = { 4900, 4600, 4400 };
/* 5.6V 辅助供電下也必须留在量程内；高限自动升档到 6V。 */
static const int VOLT_HI_MV[]     = { 5040, 5150, 5400, 5600, 5800, 6000 };
/* 速率轴统一按 B/s 存/画，刻度再自动选 B/s、KB/s、MB/s；
 * 鼠标 100~1000B/s 也能看到，高吞吐仍可自动升到 500MB/s。 */
static const int RATE_STEPS_BPS[] = {
    1024, 10240, 102400, 1048576, 10485760, 31457280, 104857600, 524288000
};

static int s_cur_hi  = 1000;
static int s_volt_lo = 4900;
static int s_volt_hi = 5040;
static int s_rate_hi = 1024;

/* 曲线点缓冲（复用，不每帧 malloc） */
static float s_amp[BSP_HIST_POINTS];
static float s_volt[BSP_HIST_POINTS];
static float s_rx[BSP_HIST_POINTS];
static float s_tx[BSP_HIST_POINTS];

/* 当前波形页的实时对象：定时 tick 只更新曲线/读数，不重建整页 */
static lv_obj_t *s_chart;
static lv_chart_series_t *s_sa;
static lv_chart_series_t *s_sb;
static lv_obj_t *s_row1, *s_row2, *s_row3;
static lv_obj_t *s_axis_left[3];
static uint32_t s_swap_block_until; /* 长按后一段时间禁止点图切模式 */
static float s_point_step;          /* 相邻两点横向像素间距 */
static uint32_t s_seen_gen;         /* 上次画进 chart 的历史代数 */
static int64_t s_sample_us;         /* 本次历史写入chart的时间 */
static uint32_t s_anim_dur_us = 200000u; /* 按实际采样间隔自适应的插值时长 */
static int s_chart_x_last;          /* 上次设置的chart.x，避免重复invalidate */
/* 三行读数共用一个单位开关：点三行区域内任意位置，三行一起切换 */
static bool s_small_units;   /* A→mA、V→mV、Ah→mAh 一起 */
static bool s_rate_mb;       /* 下载/上传一起 KB/s↔MB/s */

/* ---------------- 前向声明 ---------------- */
static void wave_swap_cb(lv_event_t *e);
static void wave_long_cb(lv_event_t *e);
static void wave_unit_cb(lv_event_t *e);
static void wave_next_port_cb(lv_event_t *e);

/* ---------------- 小工具 ---------------- */

static const char *rate_str_unit(char *b, size_t n, uint32_t bps)
{
    /* 低于 1KB/s 时保留整数 B/s（鼠标/键盘这类低速设备用）；
     * 超过 1KB/s 自动换 KB/s，超过 1MB/s 自动换 MB/s，避免 B/s 数字太长。 */
    if (bps < 1024u) {
        snprintf(b, n, "%u B/s", (unsigned)bps);
    } else if (bps < 1024u * 1024u) {
        snprintf(b, n, "%.1f KB/s", (double)bps / 1024.0);
    } else {
        snprintf(b, n, "%.2f MB/s", (double)bps / (1024.0 * 1024.0));
    }
    return b;
}

static const char *speed_word(hub_speed_t s)
{
    switch (s) {
    case HUB_SPD_SS: return "5G";
    case HUB_SPD_HS: return "480M";
    case HUB_SPD_FS: return "12M";
    case HUB_SPD_LS: return "1.5M";
    default:         return "未连接";
    }
}

/** 按握手速率给速率轴一个起点（只作起点，实测超出会再抬） */
static int rate_base_bps(hub_speed_t s)
{
    (void)s;
    /* 起点压到 1KB/s，低速外设才有可见曲线；有实际高峰时由 fit_up 自动升档。 */
    return 1024;
}

/** 图表内部单位：1MB/s 以下统一用 B/s（保留小数精度），1MB/s以上改用KB/s，
 * 避免 LVGL 对 3e9 级整数做缩放乘法溢出。
 *
 * 之前阈值只有10KB/s：6.1KB/s 会把量程抬到10KB/s并切到整数KB/s单位，
 * 6.1→6、5.7→6 四舍五入后两点相同，画出来就是一条直线。
 * 返回图表 hi；真正的单位缩放由 rate_chart_div 给出。 */
static int rate_chart_hi(int hi_bps)
{
    return hi_bps < 1024 * 1024 ? hi_bps : hi_bps / 1024;
}

static float rate_chart_div(int hi_bps)
{
    return hi_bps < 1024 * 1024 ? 1.0f : 1024.0f;
}

/** 坐标轴单位自动选择（数值是 rate_chart_hi 的图表单位）。 */
static void rate_axis_scale(int hi_bps, float *div, const char **unit)
{
    /* 图表值在低量程是 B/s：/1024 显示为 K；高量程图表值已是 KB：/1024显示为M。 */
    if (hi_bps < 1024 * 1024) { *div = 1024.0f; *unit = "K"; }
    else                      { *div = 1024.0f; *unit = "M"; }
}

/** 纳入量程上限（只升不降，避免坐标轴在边界来回跳） */
static void fit_up(int v, int *cur, const int *steps, int n)
{
    for (int i = 0; i < n; i++) {
        if (v <= steps[i]) { if (steps[i] > *cur) *cur = steps[i]; return; }
    }
    *cur = steps[n - 1];
}

/** 电压下限只降不升：跌落时才值得把下界放低 */
static void fit_lo(int v, int *cur)
{
    for (int i = 0; i < 3; i++) {
        if (v > VOLT_LO_MV[i]) {
            if (VOLT_LO_MV[i] < *cur) *cur = VOLT_LO_MV[i];
            return;
        }
    }
    *cur = VOLT_LO_MV[2];
}

/**
 * 刻度文字（与模拟器 axis_label() 同款）：
 *   0 → "0"；<1 → 2 位小数；<10 → 1 位；其余整数；去掉尾零。
 * dec>0 强制保留该位数 —— 电压量程只有 0.14V，取整会让三个刻度撞成一样。
 */
static void axis_label(char *b, size_t n, int v, float div, const char *unit, int dec)
{
    float x = (float)v / div;
    if (dec > 0 && x != 0.0f) {
        snprintf(b, n, "%.*f%s", dec, (double)x, unit ? unit : "");
        return;
    }
    if (x == 0.0f)      snprintf(b, n, "0");
    else if (x < 1.0f)  snprintf(b, n, "%.2f", (double)x);
    else if (x < 10.0f) snprintf(b, n, "%.1f", (double)x);
    else                snprintf(b, n, "%.0f", (double)x);

    /* 去掉尾零：5.0 → 5；0.50 → 0.5；0.75 保留 */
    size_t l = strlen(b);
    if (l >= 2 && b[l - 1] == '0' && b[l - 2] == '.') {
        b[l - 1] = '\0';
        if (l >= 3 && b[l - 3] >= '0' && b[l - 3] <= '9') b[l - 2] = '\0';
    }
    if (unit && unit[0]) {
        size_t cur = strlen(b);
        snprintf(b + cur, n - cur, "%s", unit);
    }
}

/**
 * 画左右两轴刻度（顶 / 中 / 底三点）。
 *
 * @param u2 NULL 表示这个模式不画右轴（速率模式两条曲线共用左轴）
 */
static void wave_axes(lv_obj_t *s, int x, int y, int w, int h, int axis_w,
                      int lo1, int hi1, float div1, uint32_t col1, const char *u1, int dec1,
                      int lo2, int hi2, float div2, uint32_t col2, const char *u2, int dec2)
{
    char b[20];
    lv_point_t sz;
    const int top = y + 3, mid = y + h / 2 - 7, bot = y + h - 15;

    const int vals1[3] = { hi1, (lo1 + hi1) / 2, lo1 };
    const int ys1[3]   = { top, mid, bot };
    for (int i = 0; i < 3; i++) {
        /* 只有顶值带单位，中间/底值只写数字，刻度列更干净 */
        axis_label(b, sizeof(b), vals1[i], div1, i == 0 ? u1 : "", dec1);
        lv_txt_get_size(&sz, b, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        s_axis_left[i] = uiw_text(s, b, x + axis_w - sz.x - 5, ys1[i], &font_12, col1);
    }

    if (!u2) return;

    const int vals2[3] = { hi2, (lo2 + hi2) / 2, lo2 };
    const int ys2[3]   = { top, mid, bot };
    for (int i = 0; i < 3; i++) {
        axis_label(b, sizeof(b), vals2[i], div2, i == 0 ? u2 : "", dec2);
        lv_txt_get_size(&sz, b, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        uiw_text(s, b, x + w - sz.x - 6, ys2[i], &font_12, col2);
    }
}

/* ---------------- 右栏 ---------------- */

static void wave_set_label(lv_obj_t *l, const char *txt)
{
    if (l && strcmp(lv_label_get_text(l), txt) != 0) lv_label_set_text(l, txt);
}

static void wave_update_rows(const mon_sample_t *m, const hub_port_t *hp,
                              int pi, bool rate_mode)
{
    char b[32];
    if (rate_mode) {
        char r1[24] = "—", r2[24] = "—";
        if (hp->connected) {
            rate_str_unit(r1, sizeof(r1), hp->rx_bps);
            rate_str_unit(r2, sizeof(r2), hp->tx_bps);
        }
        snprintf(b, sizeof(b), "下载 %s", r1);
        wave_set_label(s_row1, b);
        snprintf(b, sizeof(b), "上传 %s", r2);
        wave_set_label(s_row2, b);
        snprintf(b, sizeof(b), "连接 %s", speed_word(hp->speed));
        wave_set_label(s_row3, b);
    } else {
        if (m->valid) {
            if (s_small_units) snprintf(b, sizeof(b), "电流 %dmA", (int)m->current_ma);
            else               snprintf(b, sizeof(b), "电流 %.2fA", (double)(m->current_ma / 1000.0f));
            wave_set_label(s_row1, b);
            if (s_small_units) snprintf(b, sizeof(b), "电压 %dmV", (int)m->vbus_mv);
            else               snprintf(b, sizeof(b), "电压 %.2fV", (double)(m->vbus_mv / 1000.0f));
            wave_set_label(s_row2, b);
        } else {
            wave_set_label(s_row1, "电流 --");
            wave_set_label(s_row2, "电压 --");
        }
        if (ui_state()->reset_done_port == pi) {
            wave_set_label(s_row3, "电量 已清零");
        } else if (s_small_units) {
            snprintf(b, sizeof(b), "电量 %dmAh", (int)bsp_power_charge_mah(pi));
            wave_set_label(s_row3, b);
        } else {
            snprintf(b, sizeof(b), "电量 %.2fAh",
                     (double)bsp_power_charge_mah(pi) / 1000.0);
            wave_set_label(s_row3, b);
        }
    }
}

/* 静态网格：chart 滚动时网格必须留在原地，否则会左右抽搐。
 * 几何与 LVGL chart 的 draw_div_lines 对齐：pad=4，横 4 条、竖 12 条。 */
static void wave_grid_line(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x1B1F26), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
}

/* ---------------- 页面 ---------------- */

lv_obj_t *ui_page_build_wave(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);

    ui_state_t *st = ui_state();
    int pi = st->sel_port;
    if (pi < 0 || pi >= BSP_MON_CH_NUM) pi = 0;

    const bsp_state_t *bs = bsp_board_state();
    const mon_sample_t *m = &bs->mon[pi];
    const hub_port_t *hp  = &bs->hub.port[pi];
    bool rate_mode = (st->wave_mode == 1);

    /* ---- 取历史（速率与电共用同一条环形，点数必然相同） ---- */
    int n  = (int)bsp_hist_copy(pi, s_amp, s_volt);
    int nr = (int)bsp_hist_copy_rates(pi, s_rx, s_tx);

    /* ---- 量程：先重置再按数据撑档 ---- */
    s_cur_hi  = CUR_STEPS_MA[0];
    s_volt_lo = VOLT_LO_MV[0];
    s_volt_hi = VOLT_HI_MV[0];
    s_rate_hi = rate_base_bps(hp->speed);

    if (!rate_mode) {
        for (int i = 0; i < n; i++) {
            if (!isnan(s_amp[i]))  fit_up((int)s_amp[i], &s_cur_hi, CUR_STEPS_MA, 4);
            if (!isnan(s_volt[i])) {
                fit_up((int)s_volt[i], &s_volt_hi, VOLT_HI_MV,
                       (int)(sizeof(VOLT_HI_MV) / sizeof(VOLT_HI_MV[0])));
                fit_lo((int)s_volt[i], &s_volt_lo);
            }
        }
    } else {
        float peak = 0;
        for (int i = 0; i < nr; i++) {
            /* 历史缓冲是 KB/s float；速率轴统一用 B/s 整数。 */
            if (!isnan(s_rx[i]) && s_rx[i] * 1024.0f > peak) peak = s_rx[i] * 1024.0f;
            if (!isnan(s_tx[i]) && s_tx[i] * 1024.0f > peak) peak = s_tx[i] * 1024.0f;
        }
        if (peak > (float)s_rate_hi) {
            fit_up((int)peak, &s_rate_hi, RATE_STEPS_BPS,
                   (int)(sizeof(RATE_STEPS_BPS) / sizeof(RATE_STEPS_BPS[0])));
        }
    }

    /* ---- 图表外框 ---- */
    uiw_box_bd(s, CH_X, CH_Y, CH_W, CH_H, 0x12141A, 0x20242B, 6);

    /* 绘图区左右各让出 AXIS_W 给刻度。
     * 速率模式只有左轴，把右侧 42px 还给曲线 —— 横向多几个点，波形不被挤窄。 */
    int plot_x = CH_X + AXIS_W;
    int plot_w = CH_W - AXIS_W - (rate_mode ? 6 : AXIS_W);
    int plot_h = CH_H - 6;

    /* 绘图区需要一个裁剪父容器：每来一个新点，chart 先右移一个点距，
     * 再用 200ms 线性动画滑回 0，视觉上就是连续滚动而不是 5Hz 跳一格。 */
    lv_obj_t *plot = lv_obj_create(s);
    lv_obj_set_pos(plot, plot_x, CH_Y + 3);
    lv_obj_set_size(plot, plot_w, plot_h);
    lv_obj_set_style_bg_opa(plot, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(plot, 0, 0);
    lv_obj_set_style_radius(plot, 0, 0);
    lv_obj_set_style_pad_all(plot, 0, 0);
    lv_obj_remove_flag(plot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(plot, LV_OBJ_FLAG_CLICKABLE);
    s_point_step = (float)(plot_w - 8) / (float)(WAVE_DISPLAY_POINTS - 1);

    /* 固定网格画在 chart 下层，chart 只负责曲线；这样滚动时网格不动。 */
    int gw = plot_w - 8;
    int gh = plot_h - 8;
    for (int i = 0; i < 4; i++) {
        int gy = 4 + (gh * i) / 3;
        wave_grid_line(plot, 0, gy, plot_w, 1);
    }
    for (int i = 0; i < 12; i++) {
        int gx = 4 + (gw * i) / 11;
        wave_grid_line(plot, gx, 0, 1, plot_h);
    }

    lv_obj_t *c = lv_chart_create(plot);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(c, 0, 0);
    lv_obj_set_size(c, plot_w, plot_h);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    lv_obj_set_style_shadow_width(c, 0, LV_PART_ITEMS);
    lv_obj_set_style_pad_all(c, 4, 0);
    lv_obj_set_style_line_width(c, 1, LV_PART_MAIN);
    lv_obj_set_style_line_color(c, lv_color_hex(0x1B1F26), LV_PART_MAIN);
    lv_obj_set_style_line_width(c, 2, LV_PART_ITEMS);
    lv_obj_set_style_line_rounded(c, false, LV_PART_ITEMS);
    lv_obj_set_style_width(c, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(c, 0, LV_PART_INDICATOR);
    lv_chart_set_type(c, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(c, WAVE_DISPLAY_POINTS);
    lv_chart_set_div_line_count(c, 0, 0);

    int lo1 = 0, hi1 = 1, lo2 = 0, hi2 = 1;
    const char *u1 = "A", *u2 = "V";
    float div1 = 1000.0f, div2 = 1000.0f;
    int dec1 = 0, dec2 = 0;
    uint32_t col1 = C_GREEN, col2 = 0x5C8CFF;

    /* LVGL 9 里曲线所属的轴在 add_series() 时固定，之后没有接口可改。
     * 所以按模式决定 sb 挂哪根轴：电模式挂副轴（电压），速率模式也挂主轴（共用）。 */
    lv_chart_axis_t axis_b = rate_mode ? LV_CHART_AXIS_PRIMARY_Y : LV_CHART_AXIS_SECONDARY_Y;
    lv_chart_series_t *sa = lv_chart_add_series(c, lv_color_hex(col1), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_series_t *sb = lv_chart_add_series(c, lv_color_hex(col2), axis_b);

    s_chart = c;
    s_sa = sa;
    s_sb = sb;
    s_chart_x_last = 0;

    if (!rate_mode) {
        lo1 = 0;            hi1 = s_cur_hi;
        lo2 = s_volt_lo;    hi2 = s_volt_hi;
        div1 = 1000.0f; u1 = "A"; dec1 = 0;
        div2 = 1000.0f; u2 = "V"; dec2 = 2;
        col1 = C_GREEN; col2 = 0x5C8CFF;

        /* 只显示最近WAVE_DISPLAY_POINTS个原始点；不足则在开头补NONE。 */
        for (int i = n; i < WAVE_DISPLAY_POINTS; i++) {
            lv_chart_set_next_value(c, sa, LV_CHART_POINT_NONE);
            lv_chart_set_next_value(c, sb, LV_CHART_POINT_NONE);
        }
        int first = n > WAVE_DISPLAY_POINTS ? n - WAVE_DISPLAY_POINTS : 0;
        for (int i = first; i < n; i++) {
            lv_chart_set_next_value(c, sa,
                isnan(s_amp[i]) ? LV_CHART_POINT_NONE : (lv_value_precise_t)(int)s_amp[i]);
            lv_chart_set_next_value(c, sb,
                isnan(s_volt[i]) ? LV_CHART_POINT_NONE : (lv_value_precise_t)(int)s_volt[i]);
        }
    } else {
        /* 上传、下载共用**同一根 Y 轴**（同量纲，共用才有可比性）。
         * 历史存的是 KB/s float；这里转成整数 B/s，低速鼠标也能画。 */
        lo1 = 0; hi1 = rate_chart_hi(s_rate_hi);
        rate_axis_scale(s_rate_hi, &div1, &u1);
        dec1 = 0;
        col1 = 0x2ED3C6; col2 = 0xB48CF2;

        float cdiv = rate_chart_div(s_rate_hi);
        for (int i = nr; i < WAVE_DISPLAY_POINTS; i++) {
            lv_chart_set_next_value(c, sa, LV_CHART_POINT_NONE);
            lv_chart_set_next_value(c, sb, LV_CHART_POINT_NONE);
        }
        int first = nr > WAVE_DISPLAY_POINTS ? nr - WAVE_DISPLAY_POINTS : 0;
        for (int i = first; i < nr; i++) {
            int v_rx = isnan(s_rx[i]) ? 0 : (int)(s_rx[i] * 1024.0f / cdiv + 0.5f);
            int v_tx = isnan(s_tx[i]) ? 0 : (int)(s_tx[i] * 1024.0f / cdiv + 0.5f);
            lv_chart_set_next_value(c, sa, v_rx);
            lv_chart_set_next_value(c, sb, v_tx);
        }
    }

    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y, lo1, hi1);
    if (!rate_mode) lv_chart_set_range(c, LV_CHART_AXIS_SECONDARY_Y, lo2, hi2);
    lv_chart_set_series_color(c, sa, lv_color_hex(col1));
    lv_chart_set_series_color(c, sb, lv_color_hex(col2));

    /* ---- Y 轴刻度 ---- */
    if (!rate_mode) {
        wave_axes(s, CH_X, CH_Y, CH_W, CH_H, AXIS_W,
                  lo1, hi1, div1, col1, u1, dec1,
                  lo2, hi2, div2, col2, u2, dec2);
    } else {
        wave_axes(s, CH_X, CH_Y, CH_W, CH_H, AXIS_W,
                  lo1, hi1, div1, col1, u1, dec1,
                  0, 0, 1.0f, col2, NULL, 0);    /* 右轴空 */
    }

    /* ---- 图表热区：整块图表（含刻度）都可点，切换 电流/电压 ↔ 速率 ----
     * 这样就不需要单独的"切到速率"按钮。放在图表之后创建，盖在曲线上层，
     * 但它是透明热区，不会影响绘制。 */
    lv_obj_t *chart_hit = uiw_hit_area_quiet(s, CH_X, CH_Y, CH_W, CH_H, -1);
    lv_obj_add_event_cb(chart_hit, wave_swap_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(chart_hit, wave_long_cb, LV_EVENT_LONG_PRESSED, NULL);

    /* ---- 右侧：端口按钮 + 三行读数 ----
     * 重置电量不再占按钮：电流/电压模式下长按波形图即可。
     * 三行颜色与曲线一致，速率模式直接标出下载/上传。 */
    {
        char pbuf[24];
        snprintf(pbuf, sizeof(pbuf), "端口 %d/%d", pi + 1, BSP_MON_CH_NUM);
        lv_obj_t *pb = uiw_box_bd(s, ROW_X, 26, 110, 44,
                                  0x17222E, 0x33566F, 8);
        uiw_text_c(pb, pbuf, 0, 4, 110, 16, &font_14, C_T1);
        uiw_text_c(pb, "点击切换", 0, 25, 110, 13, &font_12, C_T3);
        lv_obj_add_flag(pb, LV_OBJ_FLAG_CLICKABLE);
        uiw_make_pressable(pb);
        lv_obj_add_event_cb(pb, wave_next_port_cb, LV_EVENT_CLICKED, NULL);

        uint32_t c1 = rate_mode ? 0x2ED3C6 : C_GREEN;
        uint32_t c2 = rate_mode ? 0xB48CF2 : 0x5C8CFF;
        uint32_t c3 = rate_mode ? C_T2 : C_T1;
        s_row1 = uiw_text(s, "", ROW_X, ROW_Y0, &fontb_12, c1);
        s_row2 = uiw_text(s, "", ROW_X, ROW_Y0 + ROW_DY, &fontb_12, c2);
        s_row3 = uiw_text(s, "", ROW_X, ROW_Y0 + ROW_DY * 2, &fontb_12, c3);
        wave_update_rows(m, hp, pi, rate_mode);
        s_seen_gen = bsp_hist_generation();

        /* 三行共用一个透明点击区（高 70，满足触摸下限）；
         * 点这个范围任意位置，三行单位一起切换。 */
        lv_obj_t *rh = lv_obj_create(s);
        lv_obj_set_pos(rh, ROW_X - 4, ROW_Y0 - 2);
        lv_obj_set_size(rh, 114, ROW_DY * 3 + 4);
        lv_obj_set_style_bg_opa(rh, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(rh, 0, 0);
        lv_obj_set_style_radius(rh, 0, 0);
        lv_obj_set_style_pad_all(rh, 0, 0);
        lv_obj_remove_flag(rh, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(rh, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(rh, wave_unit_cb, LV_EVENT_CLICKED, NULL);
    }

    return s;
}

void ui_page_wave_tick(void)
{
    if (!s_chart || !s_sa || !s_sb || !s_row1 || !s_row2 || !s_row3) return;

    ui_state_t *st = ui_state();
    int pi = st->sel_port;
    if (pi < 0 || pi >= BSP_MON_CH_NUM) pi = 0;

    const bsp_state_t *bs = bsp_board_state();
    const mon_sample_t *m = &bs->mon[pi];
    const hub_port_t *hp  = &bs->hub.port[pi];
    bool rate_mode = (st->wave_mode == 1);

    /* UI 5Hz 和采集 5Hz 是两个独立节拍：没有新历史点时不能照样左移，
     * 否则曲线会“左移一格再弹回”，看起来就是抽搐。 */
    uint32_t gen = bsp_hist_generation();
    if (gen == s_seen_gen) {
        return;
    }
    s_seen_gen = gen;

    int n  = (int)bsp_hist_copy(pi, s_amp, s_volt);
    int nr = (int)bsp_hist_copy_rates(pi, s_rx, s_tx);

    s_cur_hi  = CUR_STEPS_MA[0];
    s_volt_lo = VOLT_LO_MV[0];
    s_volt_hi = VOLT_HI_MV[0];
    s_rate_hi = rate_base_bps(hp->speed);

    if (!rate_mode) {
        for (int i = 0; i < n; i++) {
            if (!isnan(s_amp[i]))  fit_up((int)s_amp[i], &s_cur_hi, CUR_STEPS_MA, 4);
            if (!isnan(s_volt[i])) {
                fit_up((int)s_volt[i], &s_volt_hi, VOLT_HI_MV,
                       (int)(sizeof(VOLT_HI_MV) / sizeof(VOLT_HI_MV[0])));
                fit_lo((int)s_volt[i], &s_volt_lo);
            }
        }
    } else {
        float peak = 0;
        for (int i = 0; i < nr; i++) {
            /* 历史缓冲是 KB/s float；速率轴统一用 B/s 整数。 */
            if (!isnan(s_rx[i]) && s_rx[i] * 1024.0f > peak) peak = s_rx[i] * 1024.0f;
            if (!isnan(s_tx[i]) && s_tx[i] * 1024.0f > peak) peak = s_tx[i] * 1024.0f;
        }
        if (peak > (float)s_rate_hi) {
            fit_up((int)peak, &s_rate_hi, RATE_STEPS_BPS,
                   (int)(sizeof(RATE_STEPS_BPS) / sizeof(RATE_STEPS_BPS[0])));
        }
    }

    int lo1 = 0, hi1 = 1, lo2 = 0, hi2 = 1;
    if (!rate_mode) {
        hi1 = s_cur_hi;
        lo2 = s_volt_lo; hi2 = s_volt_hi;
        for (int i = n; i < WAVE_DISPLAY_POINTS; i++) {
            lv_chart_set_next_value(s_chart, s_sa, LV_CHART_POINT_NONE);
            lv_chart_set_next_value(s_chart, s_sb, LV_CHART_POINT_NONE);
        }
        int first = n > WAVE_DISPLAY_POINTS ? n - WAVE_DISPLAY_POINTS : 0;
        for (int i = first; i < n; i++) {
            lv_chart_set_next_value(s_chart, s_sa,
                isnan(s_amp[i]) ? LV_CHART_POINT_NONE : (lv_value_precise_t)(int)s_amp[i]);
            lv_chart_set_next_value(s_chart, s_sb,
                isnan(s_volt[i]) ? LV_CHART_POINT_NONE : (lv_value_precise_t)(int)s_volt[i]);
        }
        lv_chart_set_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, lo1, hi1);
        lv_chart_set_range(s_chart, LV_CHART_AXIS_SECONDARY_Y, lo2, hi2);
    } else {
        hi1 = rate_chart_hi(s_rate_hi);
        float cdiv = rate_chart_div(s_rate_hi);
        for (int i = nr; i < WAVE_DISPLAY_POINTS; i++) {
            lv_chart_set_next_value(s_chart, s_sa, LV_CHART_POINT_NONE);
            lv_chart_set_next_value(s_chart, s_sb, LV_CHART_POINT_NONE);
        }
        int first = nr > WAVE_DISPLAY_POINTS ? nr - WAVE_DISPLAY_POINTS : 0;
        for (int i = first; i < nr; i++) {
            int v_rx = isnan(s_rx[i]) ? 0 : (int)(s_rx[i] * 1024.0f / cdiv + 0.5f);
            int v_tx = isnan(s_tx[i]) ? 0 : (int)(s_tx[i] * 1024.0f / cdiv + 0.5f);
            lv_chart_set_next_value(s_chart, s_sa, v_rx);
            lv_chart_set_next_value(s_chart, s_sb, v_tx);
        }
        lv_chart_set_range(s_chart, LV_CHART_AXIS_PRIMARY_Y, lo1, hi1);
        /* tick 中量程可能升档，刻度文字必须跟着重画（B/s→KB/s→MB/s）。 */
        float axdiv; const char *axunit;
        rate_axis_scale(s_rate_hi, &axdiv, &axunit);
        const int axvals[3] = { hi1, hi1 / 2, 0 };
        for (int k = 0; k < 3; k++) {
            char axb[24];
            axis_label(axb, sizeof(axb), axvals[k], axdiv, k == 0 ? axunit : "", 0);
            /* 只有文字真的变化才重设标签；每5Hz无脑set同一段"0"会让
             * LVGL不断重画底部刻度，看起来就是“0”在闪。 */
            if (s_axis_left[k] && strcmp(lv_label_get_text(s_axis_left[k]), axb) != 0) {
                lv_label_set_text(s_axis_left[k], axb);
                /* 刻度列右对齐：量程切换时字符串宽度会变（"5K"→"0.50"），
                 * label是自动宽度的，若不按新宽度重算x，它从左旧起点向右
                 * 撑开就会越出刻度列/跑到图表右侧。 */
                lv_point_t tsz;
                lv_txt_get_size(&tsz, axb, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
                lv_obj_set_x(s_axis_left[k], CH_X + AXIS_W - tsz.x - 5);
            }
        }
    }

    wave_update_rows(m, hp, pi, rate_mode);
    /* 新历史到达：chart先右移一个点距，之后由 frame_tick 在200ms内插值滑回0。
     * 0.9.52已经消除无新历史时的冗余标签重绘，chart重绘降到约12ms，可以恢复
     * 30fps平滑平移而不再周期性卡顿。 */
    int step = (int)(s_point_step + 0.5f);
    if (step < 1) step = 1;
    lv_obj_set_x(s_chart, step);
    s_chart_x_last = step;
    int64_t now_us = esp_timer_get_time();
    if (s_sample_us > 0) {
        int64_t interval_us = now_us - s_sample_us;
        /* 历史采样间隔实测约200ms；动画时长跟随它，保证下一次新数据到达时
         * 动画刚好结束，不会先停住等下一次更新（约200ms停顿）。 */
        if (interval_us >= 120000 && interval_us <= 500000)
            s_anim_dur_us = (uint32_t)interval_us;
    }
    s_sample_us = now_us;
}

/* 30fps：chart.x按采样后经过的时间从point_step滑回0。仅在x真的变化时
 * invalidate，防止动画结束后重复set_x(0)造成无意义全图重绘。 */
void ui_page_wave_frame_tick(void)
{
    if (!s_chart) return;
    int64_t dt = esp_timer_get_time() - s_sample_us;
    float phase = (float)dt / (float)s_anim_dur_us;
    if (phase < 0.0f) phase = 0.0f;
    if (phase > 1.0f) phase = 1.0f;
    int step = (int)(s_point_step + 0.5f);
    if (step < 1) step = 1;
    int x = (int)((float)step * (1.0f - phase) + 0.5f);
    if (x == s_chart_x_last) return;
    s_chart_x_last = x;
    lv_obj_set_x(s_chart, x);
}

static void wave_swap_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    /* 长按（无论电模式重置还是速率模式无动作）都会产生一次松手 CLICKED。
     * 重建页面后新对象还可能继续收到同一根手指的事件，所以用 2.5s
     * 时间窗彻底吞掉这串点击，避免在两种模式之间来回切换。 */
    if (s_swap_block_until && lv_tick_get() < s_swap_block_until) return;
    s_swap_block_until = 0;
    ui_do_act(ACT_WAVE_MODE, 0);
}

static void wave_long_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    s_swap_block_until = lv_tick_get() + 2500;
    if (ui_state()->wave_mode != 0) return;   /* 速率模式没有电量可重置 */
    ui_do_act(ACT_RESET_CHARGE, 0);
}

static void wave_unit_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    ui_state_t *st = ui_state();
    bool rate_mode = (st->wave_mode == 1);

    /* 点三行区域内任意位置：三行一起切换。
     * 电模式 A/V/Ah 同步切到 mA/mV/mAh；速率模式下载/上传同步切 KB/MB。 */
    if (rate_mode) s_rate_mb = !s_rate_mb;
    else           s_small_units = !s_small_units;

    const bsp_state_t *bs = bsp_board_state();
    int pi = st->sel_port;
    if (pi < 0 || pi >= BSP_MON_CH_NUM) pi = 0;
    wave_update_rows(&bs->mon[pi], &bs->hub.port[pi], pi, rate_mode);
}

static void wave_next_port_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    int next = (ui_state()->sel_port + 1) % BSP_MON_CH_NUM;
    ui_do_act(ACT_WAVE_PORT, next);
}
