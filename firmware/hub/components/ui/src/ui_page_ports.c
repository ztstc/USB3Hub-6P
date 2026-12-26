/**
 * @file ui_page_ports.c
 * @brief 端口总览页（P1）：6 个端口格
 *
 * 版式照搬 sim/main.c 的 tile()（86×116，x = 12 + i*90, y = 33）。
 * 数据全部来自 bsp_board_state()，没有演示值。
 *
 * 三条硬规则（docs/UI规格说明.md）：
 *   ① `valid == false` 时电流显示 "--"，**不能显示 0.00A**
 *      （传感器读不到 ≠ 电流为零）
 *   ② 端口不会断电，未连接写「空闲」，没有"断电"状态
 *   ③ 疑似限流是**只读推断**，概览格写「限流」，完整表述「疑似限流」在异常页
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "bsp_board.h"
#include "bsp_hub.h"

#include "lvgl.h"
#include "esp_log.h"
#include <stdio.h>

static const char *TAG = "pg_ports";

/* 端口格配色：绿(在用) / 琥珀(疑似限流) / 红(接近硬件限流) / 灰(空闲) */
typedef struct {
    uint32_t bg, bd, fg;
} tile_pal_t;

static const tile_pal_t PAL_ON   = { C_GREEN_D, C_GREEN_B, 0x7FD8B4 };
static const tile_pal_t PAL_WARN = { C_AMBER_D, C_AMBER_B, 0xF0C572 };
static const tile_pal_t PAL_ERR  = { C_RED_D,   C_RED_B,   0xF0A093 };
static const tile_pal_t PAL_IDLE = { C_CARD,    C_LINE,    C_T3     };

typedef struct {
    lv_obj_t *card, *dot, *num, *spd, *amp, *volt;
    /* tick 只改真正变化的 label/样式；每 200ms 无条件 set 同值样式会
     * 让 LVGL 持续 invalidate，整页看起来在闪。 */
    const tile_pal_t *last_pal;
    uint32_t last_dot;
    char last_spd[16], last_amp[16], last_volt[16];
    bool has_last;
} port_tile_t;
static port_tile_t s_tile[BSP_MON_CH_NUM];

typedef struct {
    const tile_pal_t *pal;
    uint32_t dot_color;
    char spd[16], amp[16], volt[16];
} tile_content_t;

/** 速率文案。速度位 NONE 但有电流 = 仅供电（充电线/空壳设备）。 */
static const char *speed_text(hub_speed_t spd, const mon_sample_t *m)
{
    switch (spd) {
    case HUB_SPD_SS: return "5G";
    case HUB_SPD_HS: return "480M";
    case HUB_SPD_FS: return "12M";
    case HUB_SPD_LS: return "1.5M";
    default:
        /* 「仅供电」放不进 86px 格（4 个 20px 汉字约 96px），概览写「供电」 */
        if (m->valid && m->current_ma > 50.0f) return "供电";
        return "空闲";
    }
}

/** 算出一张端口卡片当前应显示的文字与配色；builder 和 tick 共用。 */
static void tile_content(const mon_sample_t *m, hub_speed_t spd, bool anomaly, bool ovc,
                         tile_content_t *out)
{
    bool near_ilim = m->valid && m->current_ma >= BSP_PORT_ILIM_A * 1000.0f * 0.93f;

    /* 过流保护卡片使用黄色警示（与屏幕过流提示同一语义），不再是红色。 */
    if (ovc)          out->pal = &PAL_WARN;
    else if (anomaly) out->pal = &PAL_WARN;
    else if (!m->valid) out->pal = &PAL_IDLE;
    else if (spd == HUB_SPD_NONE && m->current_ma <= 50.0f) out->pal = &PAL_IDLE;
    else if (near_ilim) out->pal = &PAL_ERR;
    else              out->pal = &PAL_ON;

    if (ovc)            out->dot_color = C_AMBER;
    else if (anomaly)   out->dot_color = C_AMBER;
    else if (!m->valid) out->dot_color = C_IDLE;
    else if (spd == HUB_SPD_NONE && m->current_ma <= 50.0f) out->dot_color = C_IDLE;
    else if (near_ilim) out->dot_color = C_RED;
    else                out->dot_color = C_GREEN;

    const char *spd_txt = speed_text(spd, m);
    if (ovc) spd_txt = "过流保护";
    else if (anomaly && spd == HUB_SPD_NONE) spd_txt = "过载";
    snprintf(out->spd, sizeof(out->spd), "%s", spd_txt);

    /* 所有有效通道都显示电流，包括没有 USB 通信、只有供电/漏电的设备；
     * "空闲"只表达链路状态，不能拿来代替电流读数（低电流设备会永远看不到）。 */
    if (!m->valid) snprintf(out->amp, sizeof(out->amp), "--");
    else snprintf(out->amp, sizeof(out->amp), "%.2fA", (double)(m->current_ma / 1000.0f));

    if (!m->valid) snprintf(out->volt, sizeof(out->volt), "--");
    else snprintf(out->volt, sizeof(out->volt), "%.2fV", (double)(m->vbus_mv / 1000.0f));
}

/**
 * 单格点击回调：带端口号。
 *
 * 为什么不用 uiw_click(o, arg)：
 *   那个接口的 arg 是编译期常量，6 张卡片需要 6 个不同值，
 *   所以这里直接挂专用回调，用 user_data 带下标。
 */
static void tile_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    ui_do_act(ACT_WAVE_PORT, idx);
}

static void build_tile(lv_obj_t *p, int i, const mon_sample_t *m, hub_speed_t spd,
                       bool anomaly, bool ovc)
{
    int x = 12 + i * 90;
    int y = 26;

    tile_content_t tc;
    tile_content(m, spd, anomaly, ovc, &tc);
    const tile_pal_t *pal = tc.pal;

    lv_obj_t *card = uiw_box_bd(p, x, y, 86, 126, pal->bg, pal->bd, 7);
    /* 点卡片 → 波形页并选中该口。这是最主要的操作路径。 */
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    uiw_make_pressable(card);
    lv_obj_add_event_cb(card, tile_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

    /* 文字全部挂到卡片里（相对坐标）：卡片本身可点，文字作为子对象
     * 才能被"按文字找按钮"的自动化命中。视觉位置与改前逐像素一致。 */
    static const char *const port_names[BSP_MON_CH_NUM] = {
        "A1", "A2", "A3", "A4", "A5", "C6"
    };
    const char *no = (i >= 0 && i < BSP_MON_CH_NUM) ? port_names[i] : "";
    lv_obj_t *num_lbl = uiw_text(card, no, 8, 7, &fontb_12, pal->fg);

    /* 右上角状态圆点：一眼看出状态，不必逐个读文字 */
    lv_obj_t *dot = uiw_dot(card, 70, 9, 7, tc.dot_color);

    /* 速率/电流/电压三个读数固定白色；状态由点、卡框和端口号颜色表达。 */
    /* 「过流保护」使用专用 16px 粗体 4 字字模：不会 tofu，4×16=64px
     * 能放进 86px 卡片，比全字库的 12px 更清晰。 */
    lv_obj_t *spd_lbl = uiw_text(card, tc.spd, 8, ovc ? 34 : 32,
                                 ovc ? &fontb_16_ovc : &fontb_20, C_T1);

    /* 电流行：valid==false 必须是 "--" */
    lv_obj_t *amp_lbl = uiw_text(card, tc.amp, 8, 72, &fontb_16p, C_T1);

    /* 电压行 */
    lv_obj_t *volt_lbl = uiw_text(card, tc.volt, 8, 102, &fontb_12, C_T1);

    s_tile[i].card = card;
    s_tile[i].dot = dot;
    s_tile[i].num = num_lbl;
    s_tile[i].spd = spd_lbl;
    s_tile[i].amp = amp_lbl;
    s_tile[i].volt = volt_lbl;
    s_tile[i].last_pal = pal;
    s_tile[i].last_dot = tc.dot_color;
    snprintf(s_tile[i].last_spd, sizeof(s_tile[i].last_spd), "%s", tc.spd);
    snprintf(s_tile[i].last_amp, sizeof(s_tile[i].last_amp), "%s", tc.amp);
    snprintf(s_tile[i].last_volt, sizeof(s_tile[i].last_volt), "%s", tc.volt);
    s_tile[i].has_last = true;
}

/* 端口总览页之前只在建页时读一次快照，芯片状态/电流变化后卡片不会动；
 * 波形页有 5Hz tick，所以看起来只有波形页在更新。这里跟波形页同一节拍
 * 只改 6 张卡片的 label/配色，不重建整页，也不影响卡片点击。 */
void ui_page_ports_tick(void)
{
    const bsp_state_t *st = bsp_board_state();
    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        if (!s_tile[i].card || !s_tile[i].spd) continue;
        bool anomaly = (st->anomaly_mask >> i) & 1;
        bool ovc = (st->ovc_mask >> i) & 1;
        tile_content_t tc;
        tile_content(&st->mon[i], st->hub.port[i].speed, anomaly, ovc, &tc);

        if (!s_tile[i].has_last || strcmp(tc.spd, s_tile[i].last_spd) != 0) {
            lv_label_set_text(s_tile[i].spd, tc.spd);
            lv_obj_set_style_text_font(s_tile[i].spd, ovc ? &fontb_16_ovc : &fontb_20, 0);
            lv_obj_set_y(s_tile[i].spd, ovc ? 34 : 32);
            snprintf(s_tile[i].last_spd, sizeof(s_tile[i].last_spd), "%s", tc.spd);
        }
        if (!s_tile[i].has_last || strcmp(tc.amp, s_tile[i].last_amp) != 0) {
            lv_label_set_text(s_tile[i].amp, tc.amp);
            snprintf(s_tile[i].last_amp, sizeof(s_tile[i].last_amp), "%s", tc.amp);
        }
        if (!s_tile[i].has_last || strcmp(tc.volt, s_tile[i].last_volt) != 0) {
            lv_label_set_text(s_tile[i].volt, tc.volt);
            snprintf(s_tile[i].last_volt, sizeof(s_tile[i].last_volt), "%s", tc.volt);
        }
        if (!s_tile[i].has_last || tc.pal != s_tile[i].last_pal) {
            lv_obj_set_style_bg_color(s_tile[i].card, lv_color_hex(tc.pal->bg), 0);
            lv_obj_set_style_border_color(s_tile[i].card, lv_color_hex(tc.pal->bd), 0);
            /* 端口号跟随状态色；速率/电流/电压保持白色。 */
            lv_obj_set_style_text_color(s_tile[i].num, lv_color_hex(tc.pal->fg), 0);
            s_tile[i].last_pal = tc.pal;
        }
        if (!s_tile[i].has_last || tc.dot_color != s_tile[i].last_dot) {
            lv_obj_set_style_bg_color(s_tile[i].dot, lv_color_hex(tc.dot_color), 0);
            s_tile[i].last_dot = tc.dot_color;
        }
        s_tile[i].has_last = true;
    }
}

lv_obj_t *ui_page_build_ports(lv_obj_t *parent)
{
    lv_obj_t *s = uiw_screen(parent);
    const bsp_state_t *st = bsp_board_state();

    for (int i = 0; i < BSP_MON_CH_NUM; i++) {
        bool anomaly = (st->anomaly_mask >> i) & 1;
        bool ovc = (st->ovc_mask >> i) & 1;
        build_tile(s, i, &st->mon[i], st->hub.port[i].speed, anomaly, ovc);
    }

    /* 页码点由 shell 统一画，页面内不画（否则会出现两层） */
    return s;
}
