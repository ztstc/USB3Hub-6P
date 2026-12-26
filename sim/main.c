/*
 * LVGL 9 无头渲染器：把 560x170 界面渲染到内存并导出 PPM
 * 用途：在没有开发板的情况下，先确认 LVGL 版式与 HTML 原型是否一致
 *
 * 页面清单（对应 docs/UI规格说明.md §3 信息架构）
 *   P1 端口总览 ports      P0 待机 idle / idle_a idle_b idle_c     P2 波形 wave
 *   P3 主机性能 perf       P4 远程开机 wol                          P5 设置 settings
 *   子页：lang / wifi / wifi-scan / wifi-prov / weather / city / portpower / bright / about / update / fault
 *   update 页有 4 种状态：latest / avail / dl / fail
 *   swipe：手机桌面式分页 shell（6 主页面整页平移 + 吸附，状态栏常驻不动）
 *   wake：图片按钮 + lv_arc 长按进度三帧（0% / 50% / 100%）
 */
#include "lvgl.h"
#include "wake_img.h"
#include <stdio.h>
#include <string.h>
#include <math.h>

#define W 560
#define H 170

/* 配网 AP 名：模拟器用的固定示例值，对应一块模拟 WiFi STA MAC
 * A4:83:E7:2C:3F:2A 的末两字节 3F:2A —— 这就是 "3F2A" 的出处。
 * 真机不要写死：固件 netwifi_get_ap_ssid() 读 eFuse 里的 WiFi STA MAC，
 * 拼成 <CONFIG_NETWIFI_AP_SSID 前缀>-<MAC[4]:MAC[5] 的 4 位大写十六进制>，
 * 例如 USBHub-3F2A。GUI 必须显示该 API 的返回值，否则屏上名字与真实
 * SSID 对不上，手机会连错热点。见 firmware/hub/components/netwifi/。 */
#define PROV_AP_SSID "USBHub-3F2A"

extern const lv_font_t font_12;
extern const lv_font_t font_14;
extern const lv_font_t font_16;
extern const lv_font_t font_18;
extern const lv_font_t font_20;
extern const lv_font_t font_24;
extern const lv_font_t font_34;
extern const lv_font_t font_48;
extern const lv_font_t font_62;
extern const lv_font_t fontb_12;
extern const lv_font_t fontb_14;
extern const lv_font_t fontb_16;
extern const lv_font_t fontb_16p;   /* 端口页 16px 粗体中文（空闲/限流） */
extern const lv_font_t fontb_20;
extern const lv_font_t fontb_24;
extern const lv_font_t fontb_34;
extern const lv_font_t fontb_62;
extern const lv_font_t fontl_62;

/* 配色（与 HTML 一致） */
#define C_BG      0x0E1013
#define C_CARD    0x17191E
#define C_LINE    0x262A31
#define C_T1      0xECEEF1
#define C_T2      0xA7AEB8
#define C_T3      0x8B929C
#define C_GREEN   0x3ECF8E
#define C_GREEN_D 0x12211A
#define C_GREEN_B 0x2B5C46
#define C_AMBER   0xF2B33D
#define C_AMBER_D 0x211A10
#define C_AMBER_B 0x5C4A22
#define C_RED     0xF0553C
#define C_RED_D   0x241413
#define C_RED_B   0x5F2C26
#define C_IDLE    0x4A5058
#define C_DOT_ON  0xC7D3E3   /* 页码点：当前页（近白蓝，明显区别于未选中） */
#define C_DOT_OFF 0x4E5663   /* 页码点：非当前页（比 C_IDLE 再亮一档，0x333941 在深底上几乎看不见） */
#define C_LINK    0x8BBDF0   /* 信息蓝：链接/按钮/性能条，不与端口四色冲突 */

static uint16_t fb[W * H];

/* ============================================================
 * 交互层（模拟器专用）
 *
 * 页面构建函数只负责画，不直接决定"点了去哪"。所有可点控件统一调
 * do_act()，由后端决定行为：
 *   - sim/win（窗口版）：注册回调，做翻页 / 开子页 / 重建页面
 *   - sim（无头版）：不注册，do_act() 是空操作，渲染结果不变
 * 真机固件的 components/ui 会用同一套页面代码 + 自己的动作分派。
 * ============================================================ */

typedef enum {
    ACT_PAGE = 0,        /* arg = 0..5   切主页面 */
    ACT_SUB,             /* arg = 0..5   打开设置子页 */
    ACT_FAULT,           /* 打开「异常提示」页 */
    ACT_WAVE_PORT,       /* arg = 0..5   波形页选口（并从端口总览跳过来） */
    ACT_LANG,            /* arg = 0 中文 / 1 English */
    ACT_RESET_CHARGE,    /* arg = 0..5   长按完成：重置该口累计电量 */
    ACT_WOL_DONE,        /* 长按 1.5s 完成：发 WOL */
    ACT_WIFI_PROV,       /* 进入手机配网说明页 */
    ACT_WIFI_FORGET,     /* 忘记网络 */
    ACT_UPDATE_ACTION,   /* arg = 0 稍后 / 1 立即更新 / 2 重新检查 / 3 重试 */
    ACT_OPEN_UPDATE,     /* 从「关于」进入固件更新页 */
    ACT_DEMO_UNLOCK,     /* 关于页隐藏手势已解锁：重建页面露出演示入口 */
    ACT_TOGGLE_IPAUTO,   /* 天气定位：自动 / 手动 */
    ACT_OPEN_CITY,       /* 进入「选择城市」 */
    ACT_PICK_PROV,       /* arg = 0..11  切换省份（城市列表跟着变） */
    ACT_PICK_CITY,       /* arg = 0..11  选中城市并返回 */
    ACT_SET_OFFSCREEN,   /* arg = 0..3   自动息屏档位 */
    ACT_SET_BRIGHT,      /* arg = 0..7   亮度档 */
    ACT_FORGET_DISARM,   /* 「忘记网络」确认态超时：重建 WiFi 页恢复按钮 */
    ACT_FACTORY_RESET,   /* 关于页「恢复出厂设置」长按 2 秒完成 */
    ACT_RESET_DISARM,    /* 「已清零」提示到时：重建波形页 */
    ACT_WAVE_MODE,       /* 波形页底部小框：切换「电压电流 / 上下传速率」 */
    ACT_BRIGHT,          /* arg = 0..4   亮度档位 */
} sim_act_t;

typedef void (*sim_act_cb_t)(sim_act_t act, int arg);
static sim_act_cb_t s_act_cb;

/* 后端注册动作处理函数；传 NULL 关闭交互（无头版） */
void sim_set_action_cb(sim_act_cb_t cb) { s_act_cb = cb; }

static void do_act(sim_act_t act, int arg)
{
    if (s_act_cb) s_act_cb(act, arg);
}

/* ---- 页面之间共享的模拟状态（页面重建时不能丢） ---- */
static int   g_sel_port = 0;          /* 波形页当前选中的端口 0..5 */
static int   g_lang     = 0;          /* 0 简体中文 / 1 English */
static int   g_bright   = 4;          /* 亮度档 0..7（共 8 档）；4 = 62.5% */

/* 档位 → 百分比。四舍五入而不是截断：5/8 应该显示 63% 而不是 62%。 */
static int bright_pct(void) { return ((g_bright + 1) * 100 + 4) / 8; }
static int   g_off_idx  = 0;          /* 自动息屏：0=5 分 1=10 分 2=30 分 3=永不 */
static int   g_ip_auto  = 0;          /* 0 手动选城市 / 1 按 IP 自动定位 */
static const char *g_city = "广州";    /* 当前城市（手动选择会改它） */
static int   g_demo_hits = 0;         /* 关于页「型号」连点计数（隐藏手势） */
static uint32_t g_demo_t0 = 0;        /* 上一次点击时刻，用于判断连点间隔 */
static int   g_demo_unlocked = 0;     /* 1 = 演示入口已解锁（默认隐藏） */

/* 城市表：与 build_city() 右列顺序一致 */
static const char *const g_city_list[12] = {
    "广州", "深圳", "东莞", "佛山", "珠海", "中山",
    "惠州", "汕头", "江门", "湛江", "肇庆", "清远",
};
static int   g_wifi_connected = 1;    /* 0 已断开 / 1 已连接 */
/* 配网热点：真机 = netwifi_prov_active()；模拟器由 ACT_WIFI_PROV / 退出页面切换。
 * 配对码：真机取 netwifi_get_pair_code()（热点没开时为空串），模拟器用固定示例值。 */
/* 上行（电脑侧）是否连着：只在连着的时候才谈得上「速率」。
 * 真机取 bsp_board_state()->hub.upstream_u3 || upstream_u2。 */
/* 注意区分两个"在线"：
 *   g_up_online  = USB 上行链路是否建立（CH637 的 upstream_u3/u2）→ 决定有没有速率
 *   状态栏的「电脑离线」= 上位机软件心跳是否在线（hostlink），与 USB 链路无关
 * 二者可以同时成立：USB 插着但没跑上位机软件，就是"链速率有、电脑离线"。 */
static int   g_up_online = 1;
static int   g_prov_on = 0;
static const char *g_pair_code = "0347";
/* 「忘记网络」二次确认：第一次点击置 1，3 秒内再点才执行；超时回 0 */
static int   g_forget_arm = 0;
/* 「长按重置电量」完成后的短暂提示，到时由定时器清零 */
static int   g_reset_done_port = -1;
static int   g_ap_sel   = 0;          /* 扫描列表选中项（仅视觉） */
static float g_charge_ah[6] = { 2.84f, 1.92f, 0.41f, 0.0f, 3.27f, 1.33f };

/* 端口测量值（演示数据）。波形页与端口总览共用，保证两页数字一致。 */
typedef struct {
    float amp;
    float volt;
    int   state;
    const char *spd;
    float down_mbs;      /* 实时下传速率（MB/s，演示值） */
    float up_mbs;        /* 实时上传速率（MB/s） */
} port_meas_t;
static const port_meas_t g_port[6] = {
    { 1.21f, 5.02f, 0, "5G",     383.6f, 41.2f  },   /* SSD 硬盘盒 */
    { 1.37f, 4.98f, 0, "480M",    36.4f,  0.6f  },   /* 手机：充电 + 2.0 数据 */
    { 0.15f, 5.01f, 0, "12M",      0.024f, 0.001f},   /* USB 声卡 */
    { 0.00f, 5.01f, 2, "—",        0.0f,   0.0f  },   /* 空闲 */
    { 1.48f, 4.62f, 1, "过载",     0.0f,   0.0f  },   /* 疑似过载，流量已停 */
    { 0.05f, 4.99f, 0, "1.5M",     0.0002f, 0.0001f}, /* 键鼠 */

};


/* 分页 shell：g_parent 非 NULL 时，页面构建函数把内容画进指定容器而不是独立 screen。
 * 这是"状态栏常驻 + 内容层整页翻页"的关键，现有 15 个 build_xxx() 一行都不用改。 */
static lv_obj_t *g_parent;
static int       g_shell_mode;
static int       g_wake_state;   /* 0 待机 0% / 1 按压 50% / 2 已开机 100% */
/* 当前长按进度 0~100。同时镜像到 lv_arc 的 value（控件自己会重绘）。 */
static int       g_wake_progress;
/* 环的绘制对象。**必须有这个句柄**：进度值变化后要调 lv_obj_invalidate()
 * 才会重绘。原来用 lv_arc_set_value() 时它会自动 invalidate，改成静态变量后
 * 这条链路断了 —— 表现就是"长按没反应，过一会儿突然变成整圈"。 */
static lv_obj_t *s_wake_arc;   /* 进度环控件（lv_arc） */

/* ---------------- 基础构件 ---------------- */
static lv_obj_t *new_screen(void)
{
    lv_obj_t *s = g_parent ? lv_obj_create(g_parent) : lv_obj_create(NULL);
    lv_obj_set_size(s, W, H);
    lv_obj_set_style_bg_color(s, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(s, 0, 0);
    lv_obj_remove_flag(s, LV_OBJ_FLAG_SCROLLABLE);
    return s;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, int r)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    return o;
}

static lv_obj_t *box_bd(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, uint32_t bd, int r)
{
    lv_obj_t *o = box(p, x, y, w, h, bg, r);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(bd), 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *p, const char *s, int x, int y, const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_text_line_space(l, 0, 0);
    return l;
}

static lv_obj_t *text_r(lv_obj_t *p, const char *s, int pad, int y, const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = text(p, s, 0, y, f, col);
    lv_obj_align(l, LV_ALIGN_TOP_RIGHT, -pad, y);
    return l;
}

/* 在矩形内居中 */
static lv_obj_t *text_c(lv_obj_t *p, const char *s, int x, int y, int w, int h,
                        const lv_font_t *f, uint32_t col)
{
    lv_obj_t *l = text(p, s, x, y, f, col);
    lv_obj_set_size(l, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(l, LV_ALIGN_TOP_LEFT, x, y);
    return l;
}

static lv_obj_t *dot(lv_obj_t *p, int x, int y, int d, uint32_t col)
{
    return box(p, x, y, d, d, col, d / 2);
}

/* 折线：lv_line_set_points() 只存指针不复制，必须给每条线独立缓冲，
 * 否则同一 helper 多次调用会共用一份点数组（历史 bug：箭头全画到最后一处） */
static void line_free_cb(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

static void polyline(lv_obj_t *p, const lv_point_precise_t *src, int n,
                     int lw, uint32_t col, int rounded)
{
    lv_point_precise_t *buf = lv_malloc(sizeof(lv_point_precise_t) * n);
    if (!buf) return;
    memcpy(buf, src, sizeof(lv_point_precise_t) * n);

    lv_obj_t *l = lv_line_create(p);
    lv_line_set_points(l, buf, n);
    lv_obj_set_style_line_width(l, lw, 0);
    lv_obj_set_style_line_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_line_rounded(l, rounded ? true : false, 0);
    lv_obj_add_event_cb(l, line_free_cb, LV_EVENT_DELETE, buf);
}

static void hline(lv_obj_t *p, int x, int y, int w, uint32_t col)
{
    lv_point_precise_t pts[2] = { { (lv_value_precise_t)x, (lv_value_precise_t)y },
                                  { (lv_value_precise_t)(x + w), (lv_value_precise_t)y } };
    polyline(p, pts, 2, 1, col, 0);
}

static void vline(lv_obj_t *p, int x, int y, int h, uint32_t col)
{
    lv_point_precise_t pts[2] = { { (lv_value_precise_t)x, (lv_value_precise_t)y },
                                  { (lv_value_precise_t)x, (lv_value_precise_t)(y + h) } };
    polyline(p, pts, 2, 1, col, 0);
}

/* 三角形警示符 */
static void tri(lv_obj_t *p, int x, int y, uint32_t col)
{
    lv_point_precise_t pts[4] = {
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)y },
        { (lv_value_precise_t)(x + 10), (lv_value_precise_t)(y + 9) },
        { (lv_value_precise_t)x, (lv_value_precise_t)(y + 9) },
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)y },
    };
    polyline(p, pts, 4, 1, col, 0);
}

/* 右向箭头 ">" */
static void chevron(lv_obj_t *p, int x, int y, uint32_t col)
{
    lv_point_precise_t pts[3] = {
        { (lv_value_precise_t)x, (lv_value_precise_t)y },
        { (lv_value_precise_t)(x + 5), (lv_value_precise_t)(y + 5) },
        { (lv_value_precise_t)x, (lv_value_precise_t)(y + 10) },
    };
    polyline(p, pts, 3, 2, col, 1);
}

/* 返回箭头 "<" */
static void back_arrow(lv_obj_t *p)
{
    lv_point_precise_t pts[3] = { { 22, 10 }, { 16, 15 }, { 22, 20 } };
    polyline(p, pts, 3, 2, C_LINK, 1);
}

/* WiFi 4 格信号 */
static void wifi(lv_obj_t *p, int x, int y, int level, uint32_t on, uint32_t off, int h)
{
    int bs[4][2] = { {0, 35}, {23, 55}, {47, 75}, {70, 100} };   /* x%, height% */
    for (int i = 0; i < 4; i++) {
        int bh = h * bs[i][1] / 100;
        if (bh < 2) bh = 2;
        box(p, x + i * 4, y + h - bh, 3, bh, (i < level) ? on : off, 1);
    }
}

/* WiFi 断网（0 格 + 挖空斜线） */
static void wifi_off(lv_obj_t *p, int x, int y, int h)
{
    wifi(p, x, y, 0, C_GREEN, 0x3C424B, h);
    lv_point_precise_t sl[2] = { { (lv_value_precise_t)(x + 1), (lv_value_precise_t)(y + h) },
                                 { (lv_value_precise_t)(x + 17), (lv_value_precise_t)(y + 1) } };
    polyline(p, sl, 2, 3, C_BG, 1);        /* 挖空 */
    polyline(p, sl, 2, 2, 0xC8CED6, 1);    /* 亮线 */
}

/* 电源符号：开口圆环 + 顶部竖杠（折线画，缺口正对 12 点） */
static void power_glyph(lv_obj_t *p, int cx, int cy, int r, uint32_t col, int lw)
{
    enum { N = 48 };
    lv_point_precise_t pts[N];
    for (int i = 0; i < N; i++) {
        float a = (310.0f + 280.0f * i / (N - 1)) * 3.14159265f / 180.0f;
        pts[i].x = cx + (int)(r * cosf(a) + 0.5f) - 1;
        pts[i].y = cy + (int)(r * sinf(a) + 0.5f) - 1;
    }
    polyline(p, pts, N, lw, col, 1);

    lv_point_precise_t bar[2] = {
        { (lv_value_precise_t)(cx - 1), (lv_value_precise_t)(cy - r - 2) },
        { (lv_value_precise_t)(cx - 1), (lv_value_precise_t)(cy - (int)(r * 0.25f)) },
    };
    polyline(p, bar, 2, lw, col, 1);
}

/* 开关（34x18） */
static void switch_ctl(lv_obj_t *p, int x, int y, int on, uint32_t accent)
{
    box_bd(p, x, y, 34, 18, on ? 0x1E3A30 : 0x21252B, on ? 0x2B5C46 : 0x33383F, 9);
    dot(p, on ? x + 16 : x + 4, y + 4, 10, on ? accent : 0x6D747D);
}

static void make_pressable(lv_obj_t *o);      /* 统一按压反馈，定义在后面 */

/* 胶囊按钮 */
static lv_obj_t *pill_btn(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                          uint32_t bg, uint32_t bd, uint32_t fg)
{
    lv_obj_t *b = box_bd(p, x, y, w, h, bg, bd, 6);
    lv_obj_t *t = lv_label_create(b);
    lv_label_set_text(t, s);
    lv_obj_set_style_text_font(t, &font_12, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(fg), 0);
    lv_obj_center(t);
    make_pressable(b);      /* 按钮出厂即带按压手感 */
    return b;
}

/* ---- 长按进度按钮 ----
 * 「恢复出厂设置」「重置电量」这类不可撤销操作用长按而不是点按：
 *   按下 → 左侧出现一个小进度条，hold_ms 走满才触发 act(arg)
 *   提前松手 → 进度回零，什么都不发生
 *   触发后 → 按钮文字短暂变成 done_txt，由定时器恢复
 * 进度条画在按钮内部左侧 34px，文字相应右移，不需要额外的浮层。 */
typedef struct {
    lv_obj_t *bar;          /* 进度条前景，宽度 0..26 */
    lv_obj_t *lab;          /* 按钮文字 */
    lv_timer_t *tm;         /* 长按计时 */
    int       ms;           /* 已按住的时间 */
    int       hold_ms;      /* 需要按住多久 */
    sim_act_t act;
    int       arg;
    const char *txt;        /* 平时文字 */
    const char *done_txt;   /* 完成后短暂显示的文字 */
} hold_btn_t;

static void hold_btn_free_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    if (hb->tm) lv_timer_delete(hb->tm);
    lv_free(hb);
}

static void hold_btn_tick(lv_timer_t *t)
{
    hold_btn_t *hb = (hold_btn_t *)lv_timer_get_user_data(t);
    if (!hb) { lv_timer_delete(t); return; }
    hb->ms += 30;
    int p = hb->ms >= hb->hold_ms ? 100 : hb->ms * 100 / hb->hold_ms;
    lv_obj_set_width(hb->bar, 26 * p / 100);

    if (p >= 100) {
        lv_timer_delete(t);
        hb->tm = NULL;
        /* 先给完成反馈，再派发动作：动作可能触发整页重建，重建后这个对象就没了 */
        if (hb->lab && hb->done_txt) lv_label_set_text(hb->lab, hb->done_txt);
        do_act(hb->act, hb->arg);
    }
}

static void hold_btn_reset(hold_btn_t *hb)
{
    if (hb->tm) { lv_timer_delete(hb->tm); hb->tm = NULL; }
    hb->ms = 0;
    if (hb->bar) lv_obj_set_width(hb->bar, 0);
}

/* 静态预览用：非 0 时新建的 hold_btn 前景条直接填到该百分比，
 * 只为截图验证颜色，真机交互不受影响（默认 0）。 */
static int g_hold_preview_pct = 0;

static void hold_btn_pressed_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    hold_btn_reset(hb);
    hb->tm = lv_timer_create(hold_btn_tick, 30, hb);
}

static void hold_btn_released_cb(lv_event_t *e)
{
    hold_btn_t *hb = (hold_btn_t *)lv_event_get_user_data(e);
    if (!hb) return;
    /* 没按够就松手：进度回零，不触发 */
    if (hb->ms < hb->hold_ms) hold_btn_reset(hb);
}

/* 创建长按进度按钮。x/y/w/h 同 pill_btn()；hold_ms=0 表示不需要长按（纯点按）。 */
static lv_obj_t *hold_btn(lv_obj_t *p, int x, int y, int w, int h, const char *txt,
                          const char *done_txt, int hold_ms, uint32_t bg, uint32_t bd,
                          uint32_t fg, uint32_t bar_col, sim_act_t act, int arg)
{
    lv_obj_t *b = box_bd(p, x, y, w, h, bg, bd, 6);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);

    /* 进度槽 + 前景：槽固定 26px 宽、4px 高，前景从 0 长到 26。
     * bar_col 由调用方决定：重置电量用绿（可逆），恢复出厂用红（不可逆）。 */
    box(b, 8, (h - 4) / 2, 26, 4, 0x3A3F47, 2);
    int init_w = g_hold_preview_pct > 0 ? 26 * g_hold_preview_pct / 100 : 0;
    lv_obj_t *bar = box(b, 8, (h - 4) / 2, init_w, 4, bar_col, 2);

    lv_obj_t *lab = lv_label_create(b);
    lv_label_set_text(lab, txt);
    lv_obj_set_style_text_font(lab, &font_12, 0);
    lv_obj_set_style_text_color(lab, lv_color_hex(fg), 0);
    lv_obj_set_pos(lab, 42, (h - 14) / 2);

    hold_btn_t *hb = lv_malloc(sizeof(*hb));
    if (!hb) return b;
    hb->bar = bar; hb->lab = lab; hb->tm = NULL; hb->ms = 0;
    hb->hold_ms = hold_ms ? hold_ms : 1; hb->act = act; hb->arg = arg;
    hb->txt = txt; hb->done_txt = done_txt;

    /* 长按按钮也要有"按下去"的即时反馈：光靠进度条长出来太慢，
     * 手指按下那一刻得有反馈，否则第一反应是"没点中"。 */
    make_pressable(b);
    lv_obj_add_event_cb(b, hold_btn_pressed_cb,  LV_EVENT_PRESSED,    hb);
    lv_obj_add_event_cb(b, hold_btn_released_cb, LV_EVENT_RELEASED,   hb);
    lv_obj_add_event_cb(b, hold_btn_released_cb, LV_EVENT_PRESS_LOST, hb);
    lv_obj_add_event_cb(b, hold_btn_free_cb,     LV_EVENT_DELETE,     hb);
    return b;
}

/* 分段 chip */
static lv_obj_t *chip(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                       int active, uint32_t accent)
{
    lv_obj_t *o = box_bd(p, x, y, w, h, active ? 0x17222E : 0x16181D,
                         active ? 0x33566F : 0x262A31, 5);
    lv_obj_t *t = lv_label_create(o);
    lv_label_set_text(t, s);
    lv_obj_set_style_text_font(t, &font_12, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(active ? accent : C_T2), 0);
    lv_obj_center(t);
    return o;
}

/* 键值行：左标签 + 右值 + 可选 1px 分隔线（子页统一骨架，与 HTML .row2 一致） */
static void row2(lv_obj_t *p, int y, const char *label, const char *val,
                 uint32_t vcol, int border, const lv_font_t *vf)
{
    text(p, label, 20, y + 6, &font_12, C_T2);
    text_r(p, val, 20, y + (vf->line_height > 16 ? 3 : 6), vf, vcol);
    if (border) hline(p, 20, y + 24, 520, 0x1E2228);
}

/* 键值行（值左对齐固定列），用于右侧还要放按钮的页面 */
static void row2l(lv_obj_t *p, int y, const char *label, const char *val,
                  uint32_t vcol, int border, const lv_font_t *vf)
{
    text(p, label, 20, y + 6, &font_12, C_T3);
    text(p, val, 92, y + (vf->line_height > 16 ? 3 : 6), vf, vcol);
    if (border) hline(p, 20, y + 24, 520, 0x1E2228);
}

/* 子页统一头部：← + 标题 + 右侧状态 + 分隔线 */
static void chrome(lv_obj_t *p, const char *title, const char *right, uint32_t rc)
{
    back_arrow(p);
    text(p, title, 36, 8, &font_14, C_T1);
    if (right) text_r(p, right, 14, 9, &font_12, rc);
    hline(p, 0, 30, W, 0x1C2027);
}

/* ---------------- 状态条 ---------------- */
/* badge_state: 0 绿(已连) 1 琥珀(离线/降速) 2 灰(未配网) */
/* ---- 通用点击回调：统一转发到 do_act() ---- */
static void act_cb_page(lv_event_t *e)   { do_act(ACT_PAGE,   (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_sub(lv_event_t *e)    { do_act(ACT_SUB,    (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_port(lv_event_t *e)   { do_act(ACT_WAVE_PORT, (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_lang(lv_event_t *e)   { do_act(ACT_LANG,   (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_upd(lv_event_t *e)    { do_act(ACT_UPDATE_ACTION, (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_fault(lv_event_t *e)  { LV_UNUSED(e); do_act(ACT_FAULT, 0); }
static void act_cb_prov(lv_event_t *e)   { LV_UNUSED(e); do_act(ACT_WIFI_PROV, 0); }
static void act_cb_prov_pick(lv_event_t *e){ do_act(ACT_PICK_PROV, (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_forget(lv_event_t *e) { LV_UNUSED(e); do_act(ACT_WIFI_FORGET, 0); }
/* 「忘记网络」确认态 3 秒后自动取消。回调里只翻状态位，页面由窗口层的
 * on_action(ACT_FORGET_DISARM) 负责重建 —— 这里不直接碰页面对象。 */
static void forget_disarm_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    g_forget_arm = 0;
    do_act(ACT_FORGET_DISARM, 0);
}
static void act_cb_ipauto(lv_event_t *e) { LV_UNUSED(e); do_act(ACT_TOGGLE_IPAUTO, 0); }
static void act_cb_citypage(lv_event_t *e){ LV_UNUSED(e); do_act(ACT_OPEN_CITY, 0); }
static void act_cb_city(lv_event_t *e)   { do_act(ACT_PICK_CITY, (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_off(lv_event_t *e)    { do_act(ACT_SET_OFFSCREEN, (int)(intptr_t)lv_event_get_user_data(e)); }
static void act_cb_bright(lv_event_t *e) { do_act(ACT_SET_BRIGHT, (int)(intptr_t)lv_event_get_user_data(e)); }

/* 隐藏手势：连点「型号」5 次（每次间隔 < 1.5s）解锁演示入口。
 * 目的是不让普通用户看到"模拟疑似限流"这种测试用按钮。 */
static void act_cb_demo_tap(lv_event_t *e)
{
    LV_UNUSED(e);
    uint32_t now = lv_tick_get();
    if (g_demo_hits == 0 || now - g_demo_t0 > 1500) g_demo_hits = 0;
    g_demo_t0 = now;
    if (++g_demo_hits >= 5) {
        g_demo_hits = 0;
        g_demo_unlocked = 1;
        do_act(ACT_DEMO_UNLOCK, 0);
    }
}
static void act_cb_reset(lv_event_t *e)  { do_act(ACT_RESET_CHARGE, (int)(intptr_t)lv_event_get_user_data(e)); }
/* 「已清零」提示 1.5 秒后消失 */
static void reset_done_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    g_reset_done_port = -1;
    do_act(ACT_RESET_DISARM, 0);
}
static void act_cb_upd_page(lv_event_t *e){ LV_UNUSED(e); do_act(ACT_OPEN_UPDATE, 0); }

/* ---- 统一按压反馈 ----
 * 所有可点控件按下时缩到 96% 并叠加一层亮色，松手回弹。目的只有一个：
 * 让用户确切知道"这一下点上了"——原来按钮按下毫无变化，点击像没反应。
 * 用 transform_scale 而不是改尺寸：缩放不影响布局，也不会把相邻控件挤动。 */
static void press_anim_cb(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    lv_obj_set_style_transform_scale_x(o, (lv_coord_t)v, 0);
    lv_obj_set_style_transform_scale_y(o, (lv_coord_t)v, 0);
}

static void press_anim_run(lv_obj_t *o, int from, int to, uint32_t ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, press_anim_cb);
    lv_anim_start(&a);
}

static void press_down_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if (!o) return;

    /* 按下反馈分两类，都要"看得出来但不刺眼"：
     *
     * ① 透明热区（bg_opa=TRANSP，如"检查更新""选择城市"整行）：
     *    之前把它改成 70% 不透明，会冒出 LVGL 默认的**白色底** —— 整条变白，极突兀。
     *    改成叠一层 10% 的白：像手机上点列表行的效果，有反馈但不跳。
     *    另外它没有子对象，光靠下面那个缩放动画是**完全看不出来**的，
     *    所以这层淡淡的提亮才是它唯一的可见反馈。
     *
     * ② 实心控件：把背景色朝白色混 8%，而不是压 opacity。
     *    压 opacity 会让它透出黑底、看起来"变暗脏掉"，也不对。 */
    lv_opa_t base = lv_obj_get_style_bg_opa(o, LV_PART_MAIN);
    if (base == LV_OPA_TRANSP) {
        lv_obj_set_style_bg_color(o, lv_color_hex(0xFFFFFF), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(o, LV_OPA_20, LV_STATE_PRESSED);   /* 20%：能看出按了，又不发白 */
    } else {
        lv_color_t c  = lv_obj_get_style_bg_color(o, LV_PART_MAIN);
        lv_color_t hi = lv_color_mix(lv_color_hex(0xFFFFFF), c, 20);  /* 20/255 ≈ 8% 提亮 */
        lv_obj_set_style_bg_color(o, hi, LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, LV_STATE_PRESSED);
    }
    press_anim_run(o, 256, 250, 90);        /* 轻微缩放，250/256 ≈ 97.7% */
}

static void press_up_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target(e);
    if (!o) return;
    /* 恢复 PRESSED 态的背景：透明热区回到全透明，实心控件回到 COVER */
    lv_opa_t base = lv_obj_get_style_bg_opa(o, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o, base, LV_STATE_PRESSED);
    press_anim_run(o, 250, 256, 110);
}

/* 把一个对象变成"有点击手感"的控件：按下缩放 + 松手回弹。
 * 只对已经有 CLICKABLE 的对象调用，它不负责加可点标志。 */
static void make_pressable(lv_obj_t *o)
{
    if (!o) return;
    lv_obj_add_event_cb(o, press_down_cb, LV_EVENT_PRESSED,  NULL);
    lv_obj_add_event_cb(o, press_up_cb,   LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(o, press_up_cb,   LV_EVENT_PRESS_LOST, NULL);
}

/* 给任意已创建对象挂"点击 → 动作" */
static void click_to(lv_obj_t *o, lv_event_cb_t cb, int arg)
{
    if (!o) return;
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    make_pressable(o);                  /* 统一按压反馈，避免"点了没反应"的错觉 */
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
}

/* 透明热区：给纯绘制的行/开关/图标加可点区域（子对象全部关掉可点，避免互相遮挡） */
static lv_obj_t *hit_area(lv_obj_t *p, int x, int y, int w, int h,
                          lv_event_cb_t cb, int arg)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    click_to(o, cb, arg);
    return o;
}

/* 同上，但**按下时不做背景高亮**。
 * 用在"开关"这类自带明确状态变化的控件上：点击后开关本身会 on/off，
 * 那已经是最清楚的反馈。再叠一层 20% 白，等于给 84×32 的整块热区打上亮底，
 * 看起来就是"整个开关区域亮起来了"——这是用户反馈的问题。 */
static lv_obj_t *hit_area_quiet(lv_obj_t *p, int x, int y, int w, int h,
                                lv_event_cb_t cb, int arg)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)(intptr_t)arg);
    return o;
}

/* 状态栏是常驻层，里面既有角标又有文字/图标，逐个加可点容易互相遮挡。
 * 做法：整层可点，子对象全部不可点，点击时按 x 判断落在哪个区域。 */
static int g_hdr_has_alert;

static void header_click_cb(lv_event_t *e)
{
    lv_indev_t *ind = lv_event_get_indev(e);
    if (!ind) return;
    lv_point_t pt = { 0, 0 };
    lv_indev_get_point(ind, &pt);

    /* 异常角标在 x≈377–478；给点余量，避免贴边点不中 */
    if (g_hdr_has_alert && pt.x >= 368 && pt.x <= 486 && pt.y <= 30) {
        do_act(ACT_FAULT, 0);
    }
}

static void disable_child_clicks(lv_obj_t *o)
{
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(o, i);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
        disable_child_clicks(c);
    }
}

static void status_bar_ex(lv_obj_t *p, const char *time, const char *date,
                          const char *link, int badge_state, const char *pwr,
                          int alert, int wlevel)
{
    text(p, time, 12, 5, &fontb_16, C_T1);
    lv_obj_t *d = text(p, date, 58, 8, &font_12, C_T3);
    lv_obj_update_layout(p);
    int bx = 58 + lv_obj_get_width(d) + 14;

    uint32_t bbg, bbd, bfg;
    if (badge_state == 0)      { bbg = 0x14251C; bbd = 0x24503C; bfg = 0x7FE0B0; }
    else if (badge_state == 1) { bbg = 0x241C10; bbd = 0x5C4A22; bfg = 0xF0C572; }
    else                       { bbg = 0x17191E; bbd = 0x2C3037; bfg = C_T3; }

    /* 宽度按文字实测：8(左) + 5(点) + 5(间距) + 文字 + 9(右) */
    lv_point_t tsz;
    lv_txt_get_size(&tsz, link, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    int bw = 8 + 5 + 5 + tsz.x + 9;

    box_bd(p, bx, 5, bw, 18, bbg, bbd, 6);
    uint32_t dcol = (badge_state == 0) ? C_GREEN : (badge_state == 1 ? C_AMBER : C_IDLE);
    dot(p, bx + 8, 11, 5, dcol);
    text(p, link, bx + 18, 7, &font_12, bfg);

    if (alert) {
        /* V1.7：端口电源不可由 MCU 控制，「故障」是错的措辞。
         * 这里只表达「有 1 条只读异常提示」，配色用 L2 琥珀而非红色。 */
        lv_point_t asz;
        lv_txt_get_size(&asz, "1 项异常提示", &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int aw = 7 + 10 + 5 + asz.x + 9;
        int ax = 478 - aw;                      /* 右边界让出 wifi 图标 */
        lv_obj_t *ab = box_bd(p, ax, 5, aw, 18, C_AMBER_D, C_AMBER_B, 6);
        tri(p, ax + 7, 9, 0xF0C572);
        text(p, "1 项异常提示", ax + 20, 7, &font_12, 0xF0C572);
        (void)ab;   /* 点击由 shell_header 的整层热区统一处理，见 header_click_cb() */
    }

    wifi(p, 486, 8, wlevel, wlevel ? C_GREEN : 0x3C424B, 0x3C424B, 12);
    text_r(p, pwr, 12, 7, &fontb_12, C_T1);
}

static void status_bar(lv_obj_t *p, const char *time, const char *date,
                       const char *link, const char *pwr, int alert)
{
    status_bar_ex(p, time, date, link, 0, pwr, alert, 3);
}

/* ---------------- P1 端口总览 ---------------- */
typedef struct {
    int  id;
    const char *spd;
    const char *amp;
    const char *volt;
    int  state;      /* 0 绿 1 琥珀 2 灰 3 红 */
} port_t;

static void tile(lv_obj_t *p, int x, int y, const port_t *pt)
{
    uint32_t bg, bd, fg;
    switch (pt->state) {
    case 0: bg = C_GREEN_D; bd = C_GREEN_B; fg = 0x7FD8B4; break;
    case 1: bg = C_AMBER_D; bd = C_AMBER_B; fg = 0xF0C572; break;
    case 3: bg = C_RED_D;   bd = C_RED_B;   fg = 0xF0A093; break;
    default: bg = C_CARD; bd = C_LINE; fg = C_T3; break;
    }
    lv_obj_t *card = box_bd(p, x, y, 86, 116, bg, bd, 7);
    click_to(card, act_cb_port, pt->id - 1);   /* 点卡片 → 波形页并选中该口 */

    char no[8]; snprintf(no, sizeof(no), "%d", pt->id);
    text(p, no, x + 8, y + 7, &fontb_12, fg);

    uint32_t dc = (pt->state == 0) ? C_GREEN : (pt->state == 1 ? C_AMBER :
                  (pt->state == 3 ? C_RED : C_IDLE));
    dot(p, x + 70, y + 9, 7, dc);

    /* 速率/状态统一 20px 粗体：fontb_20 已补端口中文，不再对中文降级到 16px。
     * amp 行的「空闲/限流」用 fontb_16p（同 16px 但中文是 Dengb 粗体），
     * 否则中文比同行 0.15A 的 Semibold 细一档。 */
    text(p, pt->spd, x + 8, y + 30, &fontb_20, C_T1);
    text(p, pt->amp, x + 8, y + 67, &fontb_16p, C_T1);
    text(p, pt->volt, x + 8, y + 89, &fontb_12, fg);
}

static void page_dots(lv_obj_t *s, int cur)
{
    if (g_shell_mode) return;   /* shell 模式页码点由常驻层统一画，不随内容层滑动 */

    /* 与 shell_dots() 同一套规则：固定槽位、胶囊跟随页码。
     * 早先这里还是"胶囊写死在 252"的旧写法，非 shell 截图会误导。 */
    enum { N = 6, STEP = 12, PILL_W = 14, PILL_H = 4, DOT_D = 4 };
    const int cy    = 164;
    const int total = (N - 1) * STEP + PILL_W;
    const int x0    = (W - total) / 2 + PILL_W / 2;

    for (int i = 0; i < N; i++) {
        int cx = x0 + i * STEP;
        if (i == cur) box(s, cx - PILL_W / 2, cy - PILL_H / 2,
                          PILL_W, PILL_H, C_DOT_ON, PILL_H / 2);
        else          dot(s, cx - DOT_D / 2, cy - DOT_D / 2, DOT_D, C_DOT_OFF);
    }
}

static lv_obj_t *build_ports(void)
{
    lv_obj_t *s = new_screen();
    status_bar(s, "23:14", "11/30 周一", "USB 5G", "20.7W", 1);

    port_t pts[6] = {
        {1, "5G",    "1.21A", "5.02 V", 0},
        {2, "480M",  "1.37A", "4.98 V", 0},
        {3, "12M",   "0.15A", "5.01 V", 0},
        {4, "—",     "空闲",   "5.01 V", 2},
        /* V1.7：端口不会断电，不能写「断电 / 0.00 V」。
         * 概览格只有 90px，放不下 4 个 20px 汉字，这里用 2 字「限流」，
         * 完整表述「疑似限流」在端口状态子页与异常提示页。 */
        {5, "过载",   "1.48A", "4.62 V", 1},
        {6, "1.5M",  "0.05A", "4.99 V", 0},
    };
    for (int i = 0; i < 6; i++) tile(s, 12 + i * 90, 33, &pts[i]);
    page_dots(s, 0);
    return s;
}

/* ---------------- P2 波形 ---------------- */
/* 两种显示模式，下方小框点击互换：
 *   WMODE_ELEC  主图 = 电流(绿) / 电压(蓝)，小框 = 上传/下载速率
 *   WMODE_RATE  主图 = 下载(青) / 上传(紫)，小框 = 电流 / 电压 */
typedef enum { WMODE_ELEC = 0, WMODE_RATE = 1 } wave_mode_t;
static wave_mode_t g_wave_mode = WMODE_ELEC;

/* ---- 动态量程 ----
 * 默认档位：电流 0–1000 mA、电压 4900–5040 mV、速率 0–1 MB/s。
 * 超出当前档位上限 → 升到能放下的最小一档；只升不降，避免数值在档位边界来回跳时
 * 坐标轴跟着闪。切换端口 / 切换模式 / 手动重置时调 wave_range_reset() 回到默认档。
 * 全部用整数（mA / mV / KB/s）比较，避免浮点边界判断出错。 */
static const int CUR_STEPS_MA[]      = { 1000, 1500, 2000, 5000 }; /* 电流上限候选：1A 默认，1.5A 对应 CH217A 限流点 */
static const int VOLT_LO_STEPS_MV[] = { 4900, 4600, 4400 };      /* 电压下限候选：默认 4.9V，跌落时降档 */
static const int VOLT_STEPS_MV[]     = { 5040, 5150 };            /* 电压上限候选 */
/* 速率的默认上限由**端口握手速率**决定，而不是一律从 1MB/s 起：
 *   1.5M → 0–100 KB/s（低速键鼠，实测几 KB/s，给 100K 足够看出起伏）
 *   12M  → 0–500 KB/s（全速设备理论 1.5 MB/s，留一半余量）
 *   480M → 0–30 MB/s （高速设备理论 60 MB/s，30M 覆盖常见 U 盘/手机）
 *   5G   → 0–100 MB/s（超高速 SSD，理论 500 MB/s，100M 覆盖日常大文件拷贝）
 * 超出默认上限时仍会自动升到下一档（100K→500K→30M→100M→500M）。 */
static const int RATE_STEPS_KBS[]    = { 100, 500, 30720, 102400, 512000 };

static int s_cur_hi_ma   = CUR_STEPS_MA[0];     /* 当前生效的电流上限 */
static int s_volt_hi_mv  = VOLT_STEPS_MV[0];    /* 当前生效的电压上限 */
static int s_volt_lo_mv  = VOLT_LO_STEPS_MV[0]; /* 当前生效的电压下限 */
static int s_rate_hi_kbs = RATE_STEPS_KBS[0];   /* 当前生效的速率上限 */

static void wave_range_reset(void)
{
    s_cur_hi_ma   = CUR_STEPS_MA[0];
    s_volt_hi_mv  = VOLT_STEPS_MV[0];
    s_volt_lo_mv  = VOLT_LO_STEPS_MV[0];
    s_rate_hi_kbs = RATE_STEPS_KBS[0];
}

/* 把一个值（单位 mA / mV / KB/s）纳入量程：超过当前上限就升档。返回当前上限。 */
static int fit_step(int v, int *cur, const int *steps, int n)
{
    for (int i = 0; i < n; i++) {
        if (v < steps[i]) { if (steps[i] > *cur) *cur = steps[i]; break; }
        if (i == n - 1)   { *cur = steps[n - 1]; }                 /* 超出最大档：钉在最大档 */
    }
    return *cur;
}

static int n_steps(const int *a, size_t bytes) { return (int)(bytes / sizeof(a[0])); }

static int cur_fit(float amp)   { return fit_step((int)(amp * 1000.0f), &s_cur_hi_ma, CUR_STEPS_MA, n_steps(CUR_STEPS_MA, sizeof(CUR_STEPS_MA))); }
static int volt_fit(float volt)
{
    int mv = (int)(volt * 1000.0f);
    fit_step(mv, &s_volt_hi_mv, VOLT_STEPS_MV, n_steps(VOLT_STEPS_MV, sizeof(VOLT_STEPS_MV)));
    /* 下限：低于当前下限就降到能容纳的最小一档（只降不升） */
    for (int i = 0; i < n_steps(VOLT_LO_STEPS_MV, sizeof(VOLT_LO_STEPS_MV)); i++) {
        if (mv > VOLT_LO_STEPS_MV[i]) { if (VOLT_LO_STEPS_MV[i] < s_volt_lo_mv) s_volt_lo_mv = VOLT_LO_STEPS_MV[i]; break; }
        if (i == n_steps(VOLT_LO_STEPS_MV, sizeof(VOLT_LO_STEPS_MV)) - 1) s_volt_lo_mv = VOLT_LO_STEPS_MV[i];
    }
    return s_volt_hi_mv;
}
static int rate_fit(float mbs)  { return fit_step((int)(mbs * 1024.0f), &s_rate_hi_kbs, RATE_STEPS_KBS, n_steps(RATE_STEPS_KBS, sizeof(RATE_STEPS_KBS))); }

/* 按端口握手速率（"1.5M"/"12M"/"480M"/"5G"）取默认上限，只作为起点，
 * 之后 rate_fit() 仍可按实测值往上抬。 */
static void rate_range_for_speed(const char *spd, int *step_idx)
{
    if (!spd)                                          *step_idx = 0;
    else if (!strcmp(spd, "1.5M"))                     *step_idx = 0;   /* 100K */
    else if (!strcmp(spd, "12M"))                      *step_idx = 1;   /* 500K */
    else if (!strcmp(spd, "480M"))                     *step_idx = 2;   /* 30M  */
    else if (!strcmp(spd, "5G"))                       *step_idx = 3;   /* 100M */
    else                                               *step_idx = 0;   /* 仅供电/空口 */
}

/* 曲线下方半透明填充：lv_chart 不支持面积填充，用三角形带自己填
 * （对应 HTML 里 ctx.lineTo(w,h); lineTo(1,h); fill() 那一段） */
#define WAVE_N     60
#define WAVE_MAX   6000
static int wave_val[WAVE_N];

static void wave_area_draw(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_layer_t *layer = lv_event_get_layer(e);

    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int x0 = a.x1 + 6, x1 = a.x2 - 6;
    int y0 = a.y1 + 6, y1 = a.y2 - 6;
    int span = x1 - x0;
    int hgt  = y1 - y0;

    lv_draw_rect_dsc_t rd;
    lv_draw_rect_dsc_init(&rd);
    rd.bg_color = lv_color_hex(C_GREEN);
    rd.bg_opa   = 24;                      /* ≈9%，对齐 HTML 的 rgba(.08) */
    rd.radius   = 0;

    /* 逐列（1px）填到基线：不用三角形，避免相邻三角在共享边重复混合出梳齿 */
    for (int x = x0; x <= x1; x++) {
        int t  = (x - x0) * (WAVE_N - 1) * 100 / span;      /* 定点：t/100 = 浮点下标 */
        int i  = t / 100;
        int f  = t - i * 100;
        if (i >= WAVE_N - 1) { i = WAVE_N - 2; f = 100; }
        int v  = wave_val[i] + (wave_val[i + 1] - wave_val[i]) * f / 100;
        int y  = y1 - v * hgt / WAVE_MAX;
        if (y < y0) y = y0;
        if (y > y1) y = y1;

        lv_area_t ra = { x, y, x, y1 };
        lv_draw_rect(layer, &rd, &ra);
    }
}

/* 字节/秒 → 人看的串（波形页速率条用）。与固件 bsp_hub_rate_str() 同一套写法。 */
static const char *rate_str(char *b, size_t n, float mbs)
{
    if (mbs >= 1.0f)        snprintf(b, n, "%.1f MB/s", (double)mbs);
    else if (mbs >= 0.001f) snprintf(b, n, "%.0f KB/s", (double)(mbs * 1024.0f));
    else                    snprintf(b, n, "%.0f B/s",  (double)(mbs * 1048576.0f));
    return b;
}

static void wave_swap_cb(lv_event_t *e);     /* 底部小框：点击切换模式 */
static int  wave_rate_available(void);       /* 电脑连着 Hub 才有速率数据 */

/* 把轴上某个值写成带单位的短串。速率的 div 由调用方按档位选好：
 *   档位 ≤ 1 MB/s → div=1024（显示 KB/s）；否则 div=1048576（显示 MB/s） */
/* dec_hint：0 = 自动（按量级选小数位），>0 = 强制保留该位数。
 * 电压量程只有 0.14V，自动取整会让 5.04 / 4.97 / 4.90 三个刻度撞成一样的，
 * 所以电压轴固定 2 位小数。 */
static void axis_label(char *b, size_t n, int v, float div, const char *unit, int dec_hint)
{
    float x = (float)v / div;
    if (dec_hint > 0 && x != 0.0f) {
        snprintf(b, n, "%.*f", dec_hint, x);
        if (unit && unit[0]) strncat(b, unit, n - strlen(b) - 1);
        return;
    }
    if (x == 0.0f)       snprintf(b, n, "0");
    else if (x < 1.0f)   snprintf(b, n, "%.2f", x);             /* 0.75 */
    else if (x < 10.0f)  snprintf(b, n, "%.1f", x);             /* 1.5 / 5.0 */
    else                 snprintf(b, n, "%.0f", x);             /* 20 / 100 */
    /* 去掉尾零：5.0 → 5，1.0 → 1（连同小数点一起去掉）；0.50 → 0.5；0.75 保留 */
    size_t l = strlen(b);
    if (l >= 2 && b[l - 1] == '0' && b[l - 2] == '.') {
        b[l - 1] = '\0';                       /* 先去 0 → "5." */
        if (l >= 3 && b[l - 3] >= '0' && b[l - 3] <= '9') b[l - 2] = '\0';   /* 再去 . → "5" */
    }
    if (unit && unit[0]) strncat(b, unit, n - strlen(b) - 1);
}

/* 在图表左、右两侧画刻度。左轴：顶 / 中 / 底；右轴：顶 / 底 + 单位。
 * 文字宽度按实际串测量后右对齐（左轴）/ 左对齐（右轴），避免位数变化时错位。 */
static void wave_axes(lv_obj_t *s, int x, int y, int w, int h, int axis_w,
                      int lo1, int hi1, float div1, uint32_t col1, const char *u1, int dec1,
                      int lo2, int hi2, float div2, uint32_t col2, const char *u2, int dec2)
{
    char b[16];
    lv_point_t sz;
    const int top = y + 3, bot = y + h - 15;          /* 刻度文字的上下边界 */

    /* 左轴 */
    const int vals1[3] = { hi1, (lo1 + hi1) / 2, lo1 };
    const int ys1[3]   = { top, y + h / 2 - 7, bot };
    for (int i = 0; i < 3; i++) {
        /* 只有顶值带单位，中间/底值只写数字，刻度列更干净 */
        axis_label(b, sizeof(b), vals1[i], div1, i == 0 ? u1 : "", dec1);
        lv_txt_get_size(&sz, b, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        text(s, b, x + axis_w - sz.x - 5, ys1[i], &font_12, col1);
    }

    /* u2 == NULL：这个模式不画右轴（速率模式两条曲线共用左轴） */
    if (!u2) return;

    /* 右轴：顶 / 中 / 底 三个（与左轴对称）。文字按实测宽度右对齐到框内边距 6px，
     * 这样位数变化（5 / 5.0 / 20）都不会越过框边被裁掉 */
    const int vals2[3] = { hi2, (lo2 + hi2) / 2, lo2 };
    const int ys2[3]   = { top, y + h / 2 - 7, bot };
    for (int i = 0; i < 3; i++) {
        axis_label(b, sizeof(b), vals2[i], div2, i == 0 ? u2 : "", dec2);
        lv_txt_get_size(&sz, b, &font_12, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        text(s, b, x + w - sz.x - 6, ys2[i], &font_12, col2);
    }
    /* 两个轴的单位放在图例行末尾，不占刻度列 */

}

/* 图例：两个色点 + 名称 + 当前值。横排在绘图区上沿内侧（x 从 CH_X+AXIS_W 起），
 * 整体宽度受绘图区约束，不会伸到右侧的口选择 chip 下面。 */
static void wave_legend(lv_obj_t *s, int x, const char *n1, const char *v1, uint32_t c1,
                        const char *n2, const char *v2, uint32_t c2)
{
    dot(s, x, 40, 6, c1);
    text(s, n1, x + 9, 36, &font_12, C_T3);
    text(s, v1, x + 32, 36, &fontb_12, C_T1);
    x += 32 + 52;             /* 第二段紧跟第一段，不伸到右轴刻度列（x≈330）下面 */
    dot(s, x, 40, 6, c2);
    text(s, n2, x + 9, 36, &font_12, C_T3);
    text(s, v2, x + 32, 36, &fontb_12, C_T1);
}

/* 右栏：三个数值行。模式不同，行的含义不同。 */
static void wave_right_panel(lv_obj_t *s, const port_meas_t *pm)
{
    char nb[24], r1[20];
    const char *l1, *l2, *l3;
    const char *v1, *v2, *v3;
    char v1b[24], v2b[24], v3b[24];

    if (g_wave_mode == WMODE_ELEC) {
        /* 主图是电，右栏也显示电：与原来一致 */
        l1 = "电流"; l2 = "电压"; l3 = "电量";
        snprintf(v1b, sizeof(v1b), "%.2f A", pm->amp);
        snprintf(v2b, sizeof(v2b), "%.2f V", pm->volt);
        snprintf(v3b, sizeof(v3b), "%.2f Ah", g_charge_ah[g_sel_port]);
    } else {
        /* 主图是速率：前两行是速率，第三行显示**握手速率**（这条链路能跑多快），
         * 不再是电量——速率模式下电量与曲线无关，信息价值低。 */
        l1 = "下载"; l2 = "上传"; l3 = "链路";
        snprintf(v1b, sizeof(v1b), "%s", rate_str(r1, sizeof(r1), pm->down_mbs));
        snprintf(v2b, sizeof(v2b), "%s", rate_str(r1, sizeof(r1), pm->up_mbs));
        snprintf(v3b, sizeof(v3b), "%s", pm->spd);
        if (pm->state == 2) { snprintf(v1b, sizeof(v1b), "—"); snprintf(v2b, sizeof(v2b), "—"); }
    }
    v1 = v1b; v2 = v2b; v3 = v3b;
    (void)nb;

    /* 前两行带色点，就是图例本身（曲线颜色与右栏一一对应），不再单独画图例行。
     * 第三行（电量）不属于图表，不带点。 */
    uint32_t c1 = (g_wave_mode == WMODE_ELEC) ? C_GREEN : 0x2ED3C6;
    uint32_t c2 = (g_wave_mode == WMODE_ELEC) ? 0x5C8CFF : 0xB48CF2;

    dot(s, 378, 67, 6, c1);
    text(s, l1, 391, 62, &font_12, C_T3);
    text_r(s, v1, 12, 61, &fontb_12, C_T1);
    hline(s, 378, 82, 170, 0x1E2228);

    dot(s, 378, 93, 6, c2);
    text(s, l2, 391, 88, &font_12, C_T3);
    text_r(s, v2, 12, 87, &fontb_12, C_T1);
    hline(s, 378, 108, 170, 0x1E2228);

    text(s, l3, 391, 114, &font_12, C_T3);
    text_r(s, v3, 12, 113, &fontb_12, C_T1);

    /* 重置电量只在电模式下提供：速率模式里看不到电量，留个按钮只会让人困惑 */
    if (g_wave_mode == WMODE_ELEC) {
        hold_btn(s, 378, 132, 170, 22,
                 g_reset_done_port == g_sel_port ? "已清零" : "长按 1.5 秒，重置电量",
                 "已清零", 1500, 0x16181D, 0x2C3037, C_T2, 0x7FE0B0, ACT_RESET_CHARGE, g_sel_port);
    }
}

/* 底部小框：显示「另一组」数据的瞬时值；整条可点，点击切换主图内容。 */
static void wave_bottom_box(lv_obj_t *s, const port_meas_t *pm)
{
    lv_obj_t *box_ = box_bd(s, 12, 126, 356, 26, 0x12141A, 0x20242B, 6);
    /* 只有速率可用时才让这条小框可点（否则点了也切不出东西） */
    if (g_wave_mode == WMODE_RATE || wave_rate_available()) {
        lv_obj_add_flag(box_, LV_OBJ_FLAG_CLICKABLE);
        /* 「点击切换」这条小框原来只挂了 CLICKED，按下毫无反馈 ——
         * 而这正是最像"点了没反应"的控件。补上统一按压手感。 */
        make_pressable(box_);
        lv_obj_add_event_cb(box_, wave_swap_cb, LV_EVENT_CLICKED, NULL);
    }

    /* 布局与右栏同构：灰色标签在左、亮色数值紧跟其后，两组并排。
     * 「下载/上传」和「电压/电流」用同一套写法，用户不用重新学怎么读。 */
    char r1[20], r2[20], ln[24];
    const char *lb1, *lb2;
    const char *val1, *val2;
    char vb1[24], vb2[24];
    uint32_t vc1, vc2;

    if (g_wave_mode == WMODE_ELEC) {
        /* 主图是电 → 小框显示速率。电脑没连上 Hub 时没有速率可言，
         * 直接不显示这两项，也不给"点击切换"的入口。 */
        if (!g_up_online) {
            text(box_, "电脑未连接，没有速率数据", 10, 5, &font_12, C_T3);
            return;
        }
        lb1 = "下载"; lb2 = "上传";
        snprintf(vb1, sizeof(vb1), "%s", pm->state == 2 ? "—" : rate_str(r1, sizeof(r1), pm->down_mbs));
        snprintf(vb2, sizeof(vb2), "%s", pm->state == 2 ? "—" : rate_str(r2, sizeof(r2), pm->up_mbs));
        vc1 = 0x7FE0B0; vc2 = 0x5C8CFF;
    } else {
        /* 主图是速率 → 小框显示电 */
        lb1 = "电压"; lb2 = "电流";
        snprintf(vb1, sizeof(vb1), "%.2f V", pm->volt);
        snprintf(vb2, sizeof(vb2), "%.2f A", pm->amp);
        vc1 = 0x5C8CFF; vc2 = C_GREEN;
    }
    val1 = vb1; val2 = vb2;

    /* 第一组：标签 x=10，数值 x=44（数值宽度不定，用固定列保证两组不错位） */
    text(box_, lb1, 10, 5, &font_12, C_T3);
    text(box_, val1, 46, 5, &fontb_12, vc1);
    /* 第二组：标签 x=150，数值 x=186 */
    text(box_, lb2, 150, 5, &font_12, C_T3);
    text(box_, val2, 186, 5, &fontb_12, vc2);

    /* 「点击切换」紧跟在第二组数值之后（x=272），不孤悬在右侧角落 */
    if (g_wave_mode == WMODE_RATE || wave_rate_available())
        text(box_, "点击切换", 272, 5, &font_12, 0x5A616B);
    (void)ln;
}

/* 小框里的两种内容：mode 决定显示「速率」还是「电流/电压」 */
static void wave_swap_cb(lv_event_t *e) { LV_UNUSED(e); do_act(ACT_WAVE_MODE, 0); }
/* 能不能进入速率模式：电脑没连上 Hub 就没有速率数据 */
static int wave_rate_available(void) { return g_up_online; }

static lv_obj_t *build_wave(void)
{
    lv_obj_t *s = new_screen();
    status_bar(s, "23:14", "11/30 周一", "USB 5G", "20.7W", 0);

    const port_meas_t *pm = &g_port[g_sel_port];

    /* --- 演示数据（真机换成 bsp_board_state()->mon[] 的历史）--- */
    unsigned seed = 20261201u + (unsigned)g_sel_port * 7919u;
    int mv = (int)(pm->volt * 1000.0f);
    int base_ma = (int)(pm->amp * 1000.0f);
    static int cur_val[WAVE_N], volt_val[WAVE_N], down_val[WAVE_N], up_val[WAVE_N];
    for (int i = 0; i < WAVE_N; i++) {
        seed = seed * 1103515245u + 12345u;
        int r = (int)((seed >> 16) & 0x7FFF);
        /* 电流：围绕该口当前值 ±12% 随机游走；电压：围绕当前值 ±15mV */
        int cj = (r % (base_ma / 4 + 1)) - (base_ma / 8);
        cur_val[i]  = base_ma + cj;
        volt_val[i] = mv + ((r >> 8) % 31) - 15;
        /* 速率：下载以当前值为中心做 2 个周期的正弦，上传是小幅噪声 */
        down_val[i] = (int)(pm->down_mbs * 1024.0f * (0.55f + 0.45f * sinf(i / 4.7f)));
        up_val[i]   = (int)(pm->up_mbs * 1024.0f * (0.7f + 0.3f * sinf(i / 3.1f + 1.0f)));
        if (pm->state == 2) { down_val[i] = 0; up_val[i] = 0; }
    }

    /* --- 量程：先扫描全部点，把档位升到能容纳最大值 --- */
    wave_range_reset();
    if (g_wave_mode == WMODE_RATE) {
        /* 默认上限跟端口握手速率走，而不是一律 1MB/s */
        int idx = 0;
        rate_range_for_speed(pm->spd, &idx);
        s_rate_hi_kbs = RATE_STEPS_KBS[idx];
    }
    int cur_hi = 1, volt_hi = 1;
    int rate_hi = 1;
    for (int i = 0; i < WAVE_N; i++) {
        cur_hi  = cur_fit(cur_val[i] / 1000.0f);
        volt_hi = volt_fit(volt_val[i] / 1000.0f);
        rate_hi = rate_fit(down_val[i] / 1024.0f);
        rate_hi = rate_fit(up_val[i] / 1024.0f);
    }
    (void)cur_hi; (void)volt_hi; (void)rate_hi;

    /* --- 图表区：左侧 34px 刻度列 + 绘图区 + 右侧 34px 刻度列 --- */
    #define CH_X      12
    #define CH_Y      32
    #define CH_W      356
    #define CH_H      92
    /* 刻度列必须容得下最长的刻度串（"500M" 约 30px）+ 左右留白，
     * 34px 时 500M 会溢出到框外，改成 42 */
    #define AXIS_W    42
    box_bd(s, CH_X, CH_Y, CH_W, CH_H, 0x12141A, 0x20242B, 6);

    /* 绘图区左右各让出 AXIS_W 给刻度文字。
     * 速率模式只有左轴、右侧没有刻度，把那 42px 还给曲线 —— 横向多一些数据点，
     * 波形不会被白白挤窄。 */
    const int plot_x = CH_X + AXIS_W;
    const int plot_w = CH_W - AXIS_W - (g_wave_mode == WMODE_ELEC ? AXIS_W : 6);
    const int plot_h = CH_H - 6;

    lv_obj_t *c = lv_chart_create(s);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(c, plot_x, CH_Y + 3);
    lv_obj_set_size(c, plot_w, plot_h);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_pad_all(c, 4, 0);
    lv_obj_set_style_line_width(c, 1, LV_PART_MAIN);
    lv_obj_set_style_line_color(c, lv_color_hex(0x1B1F26), LV_PART_MAIN);
    lv_obj_set_style_line_width(c, 2, LV_PART_ITEMS);
    lv_obj_set_style_width(c, 0, LV_PART_INDICATOR);
    lv_obj_set_style_height(c, 0, LV_PART_INDICATOR);
    lv_chart_set_type(c, LV_CHART_TYPE_LINE);
    lv_chart_set_point_count(c, WAVE_N);
    lv_chart_set_div_line_count(c, 4, 12);
    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y, 0, 100);      /* 先用归一化，下面按模式填 */
    lv_chart_set_range(c, LV_CHART_AXIS_SECONDARY_Y, 0, 100);

    int lo1 = 0, hi1 = 1, lo2 = 0, hi2 = 1;        /* 两条轴的实际范围（整数） */
    const char *unit1 = "A", *unit2 = "V";
    float div1 = 1000.0f, div2 = 1000.0f;

    /* 两条曲线：主轴(左)/副轴(右)。先建 series，再按模式填数据与颜色。 */
    /* LVGL 9：曲线所属的轴在 add_series() 时就固定，之后没有接口可改。
     * 所以按模式决定 sb 挂哪根轴：电模式挂副轴（电压），速率模式也挂主轴（共用）。 */
    lv_chart_axis_t axis_b = (g_wave_mode == WMODE_ELEC)
                             ? LV_CHART_AXIS_SECONDARY_Y : LV_CHART_AXIS_PRIMARY_Y;
    lv_chart_series_t *sa = lv_chart_add_series(c, lv_color_hex(0), LV_CHART_AXIS_PRIMARY_Y);
    lv_chart_series_t *sb = lv_chart_add_series(c, lv_color_hex(0), axis_b);

    uint32_t col1 = C_GREEN, col2 = 0x5C8CFF;      /* 两条曲线颜色，按模式决定 */
    if (g_wave_mode == WMODE_ELEC) {
        lo1 = 0;            hi1 = s_cur_hi_ma;       div1 = 1000.0f;  unit1 = "A";  col1 = C_GREEN;
        lo2 = s_volt_lo_mv; hi2 = s_volt_hi_mv;      div2 = 1000.0f;  unit2 = "V";  col2 = 0x5C8CFF;
        for (int i = 0; i < WAVE_N; i++) {
            lv_chart_set_next_value(c, sa, cur_val[i]);
            lv_chart_set_next_value(c, sb, volt_val[i]);
        }
    } else {
        /* 上传、下载共用**同一根 Y 轴**（同一量纲，共用才有可比性）：
         * 两条曲线都挂主轴，副轴不画刻度。 */
        bool kb = (s_rate_hi_kbs <= 10240);
        div1 = kb ? 1.0f : 1024.0f;   unit1 = kb ? "K" : "M";
        lo1 = 0;  hi1 = s_rate_hi_kbs;
        col1 = 0x2ED3C6;   /* 下载 */
        col2 = 0xB48CF2;   /* 上传 */
        for (int i = 0; i < WAVE_N; i++) {
            lv_chart_set_next_value(c, sa, down_val[i]);
            lv_chart_set_next_value(c, sb, up_val[i]);
        }
    }
    lv_chart_set_range(c, LV_CHART_AXIS_PRIMARY_Y,   lo1, hi1);
    if (g_wave_mode == WMODE_ELEC)
        lv_chart_set_range(c, LV_CHART_AXIS_SECONDARY_Y, lo2, hi2);
    /* 每条曲线单独设色，互不影响 */
    lv_chart_set_series_color(c, sa, lv_color_hex(col1));
    lv_chart_set_series_color(c, sb, lv_color_hex(col2));

    /* --- Y 轴刻度 --- */
    /* 电压轴固定 2 位小数（量程太窄）；电流/速率交给自动。
     * 速率模式共用一根轴，右轴不再画刻度（传 axis_w=0）。 */
    int dec1 = 0, dec2 = 0;
    if (g_wave_mode == WMODE_ELEC) {
        dec2 = 2;
        wave_axes(s, CH_X, CH_Y, CH_W, CH_H, AXIS_W,
                  lo1, hi1, div1, col1, unit1, dec1,
                  lo2, hi2, div2, col2, unit2, dec2);
    } else {
        wave_axes(s, CH_X, CH_Y, CH_W, CH_H, AXIS_W,
                  lo1, hi1, div1, col1, unit1, dec1,
                  0, 0, 1.0f, col2, NULL, 0);   /* 右轴空 */
    }

    /* --- 右栏：口选择 + 当前值 --- */
    for (int i = 0; i < 6; i++) {
        char nm[16];
        snprintf(nm, sizeof(nm), "%d", i + 1);
        lv_obj_t *ch = chip(s, 378 + i * 29, 34, 25, 18, nm,
                            i == g_sel_port, 0x9CCBF0);
        click_to(ch, act_cb_port, i);
    }
    wave_right_panel(s, pm);

    /* --- 底部小框：显示「另一组」的瞬时值，点击切换模式 --- */
    wave_bottom_box(s, pm);

    page_dots(s, 1);
    return s;
}

/* ---------------- P3 主机性能 ---------------- */
static void metric_unused(void) {}


/* y0 = 这一组的顶边。整组高度 58+14=72，调用方按剩余空间算居中位置。 */
static void metric(lv_obj_t *p, int x, int y0, const char *label, const char *val,
                   const char *unit, const char *sub, int pct, uint32_t accent)
{
    text(p, label, x, y0, &font_12, C_T3);

    lv_obj_t *v = text(p, val, x, y0 + 14, &fontb_24, 0xFFFFFF);
    if (unit) {
        lv_obj_update_layout(p);
        text(p, unit, x + lv_obj_get_width(v) + 3, y0 + 28, &font_12, C_T3);
    }

    box(p, x, y0 + 48, 128, 5, 0x20242B, 3);
    if (pct > 0) box(p, x, y0 + 48, 128 * pct / 100, 5, accent, 3);

    text(p, sub, x, y0 + 58, &font_12, C_T3);
}

static lv_obj_t *build_perf(void)
{
    lv_obj_t *s = new_screen();
    status_bar(s, "23:14", "11/30 周一", "USB 5G", "20.7W", 0);

    /* V0.20：原 y0=34，内容全挤在 30–106，下面空一大截。
     * 内容区 30–160（页码点在 162），组高 72 → 居中 y0 = 30 + (130-72)/2 ≈ 59。 */
    metric(s, 12,  59, "CPU",  "23",  "%",     "i7-13700 · 58°C",  23, 0x6FA8DC);
    metric(s, 148, 59, "GPU",  "41",  "%",     "RTX 4070 · 63°C",  41, C_GREEN);
    metric(s, 284, 59, "内存", "35",  "%",     "11.4 / 32 GB",     35, C_AMBER);
    metric(s, 420, 59, "网络", "12.4", "MB/s", "↑0.8 · ↓12.4",     18, 0x9B8CFF);

    /* 本页只展示上位机上报的 4 项指标。
     * 睡眠/重启/关机属于规划中的 M6 上位机指令通道（FR-10），当前固件未实现，
     * 因此不提供任何远程操作入口 —— 见 docs/GUI与硬件功能对齐.md */
    page_dots(s, 2);
    return s;
}


/* ---------------- 开机按钮：图片按钮 + lv_arc 长按进度 ----------------
 *   - 按钮本体：lv_imagebutton（3 张 RGB565 图片，由 make_wake_img.py 生成）
 *   - 长按进度：lv_arc 控件，lv_arc_set_value() 驱动，自带 invalidate
 *   - 显示层：**只用 lv_arc 一个对象**，bg 弧当底环、indicator 弧当进度
 *
 * 为什么最终回到 lv_arc（中间走过一大段弯路，记下来免得再犯）：
 *   曾为了"只要一条连续弧"，关掉 lv_arc 的绘制、改用 lv_draw_arc 手绘。
 *   结果陷入"LVGL 角度语义到底怎样"的反复试错：
 *     · 0/90/180/270 各在哪个方位？文档只说"0° 在下、90° 在右"，
 *       没说角度增大是顺还是逆时针；
 *     · start_angle 为负会被 lv_draw_sw_mask_angle_init() 静默钳成 0；
 *     · start/end 写反画出来是**补集**（20% 反而铺满 294°）；
 *     · 圆心靠像素反推，估算偏 5px 就整盘错。
 *   每一条都要靠截图猜，代价极大且不可靠。
 *
 *   lv_arc 是官方控件，角度语义由它保证，还自带抗锯齿与端点圆角。
 *   而"两层环叠着"的病根其实是 **lv_arc + 自绘 ring 同时存在** ——
 *   正确的修法是删掉自绘层，而不是删掉 lv_arc。
 *
 * 角度怎么设：
 *   bg_angles(0, 360)  → 底环整圈
 *   rotation(270)      → 把弧的 0° 转到 12 点方向
 *   于是 indicator 从 12 点开始、顺时针增长，正是要的效果，不用换算角度。
 *
 * 模拟器静态渲染用 g_wake_state 出 0% / 50% / 100% 三帧。
 */

#define WOL_HOLD_MS 1500            /* 长按判定：1.5 秒 */
static lv_timer_t *s_wake_tmr;      /* 长按计时器（30ms 一拍） */
static int         s_wake_ms;       /* 已按住的毫秒数 */

/* 每 30ms 推进进度。到 100% 就停表并触发动作。 */
static void wake_tick_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    s_wake_ms += 30;
    int p = (s_wake_ms >= WOL_HOLD_MS) ? 100 : s_wake_ms * 100 / WOL_HOLD_MS;
    g_wake_progress = p;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, p);   /* 控件自带 invalidate */

    if (s_wake_ms >= WOL_HOLD_MS) {
        if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
        do_act(ACT_WOL_DONE, 0);
    }
}

static void wake_abort(void)
{
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_ms = 0;
    g_wake_progress = 0;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, 0);
}

static void wake_pressed_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_ms = 0;
    g_wake_progress = 0;
    if (s_wake_arc) lv_arc_set_value(s_wake_arc, 0);
    s_wake_tmr = lv_timer_create(wake_tick_cb, 30, NULL);
}

static void wake_released_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    /* 未满 1.5s 就松手（或滑出按钮）→ 进度回零，不触发 */
    if (s_wake_ms < WOL_HOLD_MS) wake_abort();
}

static void wake_image_button(lv_obj_t *p, int cx, int cy, int st)
{
    static const lv_image_dsc_t *const imgs[3] = {
        &wake_img_normal, &wake_img_press, &wake_img_on
    };
    uint32_t accent   = (st == 2) ? C_GREEN : C_AMBER;
    int      progress = (st == 2) ? 100 : (st == 1 ? 50 : 0);

    /* 重建时先清掉上一次可能还在跑的长按计时 */
    if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
    s_wake_ms = 0;
    /* 旧 ring 对象即将随旧页面销毁，先断开句柄，避免 invalidate 野指针 */
    s_wake_arc = NULL;

    /* 不再创建 lv_arc：它自己会画一圈进度弧，和我们画的环叠成两层
     * （LV_OBJ_FLAG_HIDDEN 对 arc 也无效，实测停掉 ring 后它的绿弧还在）。
     * ⚠ 只在静止态覆盖初值：长按进行中页面若被重建，不能把进度打回 0。
     * （曾经无条件赋值，导致"长按没反应、到点突然变整圈"。） */
    if (!s_wake_tmr) {
        g_wake_progress = progress;
    }


    /* 图片按钮：mid/right 传 NULL 表示不做九宫格拉伸，只画一张 72x72 */
    lv_obj_t *btn = lv_imagebutton_create(p);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_RELEASED, imgs[st], NULL, NULL);
    lv_imagebutton_set_src(btn, LV_IMAGEBUTTON_STATE_PRESSED,  imgs[st], NULL, NULL);
    lv_obj_set_size(btn, 72, 72);
    lv_obj_set_pos(btn, cx - 36, cy - 36);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(btn, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    /* 图片是方形、四角填了 C_BG 当"透明"。给按钮设圆形裁剪，
     * 让方角在视觉上真正消失（否则圆环外侧能看到四个直角，显廉价）。 */
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_clip_corner(btn, true, 0);
    /* 按钮四角填的是 C_BG，而本页底色也是 C_BG，所以不裁也看不出；
     * 但 P4 页面上按钮压在自己的卡片区，四角会露出深色方块，这里一并裁掉。 */

    lv_obj_add_event_cb(btn, wake_pressed_cb,  LV_EVENT_PRESSED,    NULL);
    lv_obj_add_event_cb(btn, wake_released_cb, LV_EVENT_RELEASED,   NULL);
    lv_obj_add_event_cb(btn, wake_released_cb, LV_EVENT_PRESS_LOST, NULL);


    /* ⚠ 进度环必须**在按钮之后创建**（Z 序在上）。
     * imagebutton 的图片是 72x72 方形、四角填了不透明 C_BG，对角半径 50.9，
     * 比环半径 42.5 还大 —— 环若在下层，四个方角会各切掉环的一段。
     * 按钮上设的 clip_corner 只裁背景/边框，对 imagebutton 的图片内容无效，
     * 所以只能靠 Z 序解决。
     * 叠在上层不会影响点击：arc 已 remove_flag(CLICKABLE)，不拦截事件。 */
    /* 进度环：单个 lv_arc。bg 弧 = 底环，indicator 弧 = 进度。 */
    lv_obj_t *arc = lv_arc_create(p);
    /* 尺寸 88 而不是 100：100 时半径 48，环顶会顶到状态栏（y≈30）下面，
     * 而且比原来明显大一圈。88 对应半径 42.5，与旧版观感一致。 */
    lv_obj_set_size(arc, 88, 88);
    lv_obj_set_pos(arc, cx - 44, cy - 44);
    /* ⚠ 三个 part 的 padding 都必须显式清零。
     * lv_arc.c 里 indicator 的半径是：
     *     indic_r = arc_r - LV_MAX4(INDICATOR 的 padding)
     * 只给 MAIN 设 pad=0 时，INDICATOR 仍用默认 padding，
     * 于是**进度弧比底环小一圈** —— 明明是一根进度条，看起来像两条不同大小的环。 */
    lv_obj_set_style_pad_all(arc, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(arc, 0, LV_PART_KNOB);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(arc, LV_OBJ_FLAG_SCROLLABLE);
    /* arc 叠在按钮之上，它自己的 MAIN 背景必须透明，否则会盖住整个按钮。
     * （放在下层时不用管，但现在它必须在上层才能不被按钮方角截断。） */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_MAIN);

    lv_arc_set_range(arc, 0, 100);
    lv_arc_set_bg_angles(arc, 0, 360);      /* 底环整圈 */
    lv_arc_set_rotation(arc, 270);          /* 0° 转到 12 点 → 进度从 12 点顺时针长 */
    lv_arc_set_value(arc, g_wake_progress);

    /* 底环颜色不能太暗：0x1E242B 和页面底色 0x0E1013 几乎一样，暗环贴着色看不见，
     * 只剩高亮的进度弧显眼 —— 视觉上就像"进度弧浮在比它更小的底环外面"，
     * 明明是同一个圆却看着分成两圈。调到 0x2E3945 能看清弧的完整轨迹。 */
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x2E3945), LV_PART_MAIN);
    lv_obj_set_style_arc_width(arc, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_MAIN);

    lv_obj_set_style_arc_color(arc, lv_color_hex(accent), LV_PART_INDICATOR); /* 进度色 */
    lv_obj_set_style_arc_width(arc, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);

    /* 不要旋钮 */
    lv_obj_set_style_bg_opa(arc, LV_OPA_TRANSP, LV_PART_KNOB);
    lv_obj_set_style_arc_width(arc, 0, LV_PART_KNOB);

    s_wake_arc = arc;



}


/* ---------------- P0 待机 ---------------- */
static lv_obj_t *build_idle(void)
{
    lv_obj_t *s = new_screen();

    /* V0.18：待机页去掉开机按钮后右半边全空。
     * 把时钟块右移、竖线推到中线附近、天气块跟到中线右侧，
     * 使「时钟 — 分隔 — 天气」横跨到画面中部，而不是全挤在左侧 60%。 */
    text(s, "23:14", 43, 36, &fontl_62, 0xFFFFFF);
    text(s, "11 月 30 日 · 周一", 45, 112, &font_12, C_T3);

    vline(s, 280, 37, 96, 0x1D2128);

    text(s, "18°", 370, 48, &font_34, C_T1);
    text(s, "多云", 370, 92, &font_14, C_T2);
    text(s, "广州 · 62%", 370, 112, &font_12, C_T3);

    if (!g_shell_mode) {
        /* 单页独立渲染（无头版 `sim.exe idle`）时没有常驻状态栏，
         * 由页面自己画 WiFi + 功率，两者同一行（y=40 / 42）。 */
        wifi_off(s, 492, 40, 13);
        text(s, "20.7W", 506, 42, &fontb_12, C_T3);
    }
    /* 分页 shell 下 WiFi 与功率都由 shell_header() 的待机态统一画在状态栏，
     * 页面内不能再画一份，否则会同时出现两个图标 / 两处功率。 */

    /* V0.13：用户要求待机页去掉开机按钮。待机页只做时钟/天气/联网状态展示，
     * 唤醒入口只在 P4 远程开机页，避免"待机屏误触"和"开机动作无处可去"。 */
    return s;
}


/* ---------------- P4 远程开机 ---------------- */
static lv_obj_t *build_wol(void)
{
    lv_obj_t *s = new_screen();
    status_bar_ex(s, "23:14", "11/30 周一", "电脑离线", 1, "6.2W", 0, 3);

    /* 左侧主机卡 330x118 */
    box_bd(s, 24, 34, 330, 110, C_CARD, C_LINE, 9);
    text(s, "DESKTOP-8F3K", 42, 48, &fontb_20, C_T1);
    /* 目标机网卡 MAC（不是本机 WiFi MAC），真机取 wol_target_str()。
     * 广播地址也别写死：真机取 wol_bcast_str()，由 IP+掩码算出。
     * 未设置 MAC 时应显示“未设置 · 去配网页添加”，按钮置灰。 */
    text(s, "A4:83:E7:2C:11:9B", 42, 80, &font_12, C_T2);
    text(s, "电脑网卡 · 已登记", 152, 80, &font_12, C_T3);

    dot(s, 42, 116, 7, C_AMBER);
    text(s, "已关机 · 可远程开机", 56, 112, &font_12, 0xF0C572);

    /* 右侧：图片按钮 + lv_arc 进度环 */
    wake_image_button(s, 470, 78, g_wake_state);
    text_c(s, "长按 1.5 秒开机", 410, 126, 120, 14, &font_12, C_T2);

    page_dots(s, 3);
    return s;
}


/* ---------------- 角度探针：实测 lv_draw_arc 的角度语义 ----------------
 * 不要在文档里猜"0° 在哪、增大往哪转"——不同版本的 mask 实现有差异，
 * 猜错的表现就是"弧的起点在 9 点、方向还倒着"。
 * 这里固定画一条 start..end 的弧，再用像素反推它实际覆盖的方位。 */
static int g_probe_start;
static int g_probe_end;

static void arc_probe_draw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(lv_event_get_target(e), &a);
    lv_point_t ctr = { (int32_t)((a.x1 + a.x2) / 2), (int32_t)((a.y1 + a.y2) / 2) };

    lv_draw_arc_dsc_t dsc;
    lv_draw_arc_dsc_init(&dsc);
    dsc.center = ctr;
    dsc.radius = 40;
    dsc.width  = 6;
    dsc.rounded = 0;
    dsc.opa = LV_OPA_COVER;
    dsc.color = lv_color_hex(0xFF8800);
    dsc.start_angle = g_probe_start;
    dsc.end_angle   = g_probe_end;
    lv_draw_arc(layer, &dsc);
}

static lv_obj_t *build_arc_probe(int start, int end)
{
    lv_obj_t *s = new_screen();
    g_probe_start = start;
    g_probe_end   = end;
    lv_obj_t *o = lv_obj_create(s);
    lv_obj_set_size(o, 120, 120);
    lv_obj_set_pos(o, 220, 25);            /* 圆心 (280, 85) */
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, arc_probe_draw, LV_EVENT_DRAW_MAIN, NULL);
    return s;
}

/* ---------------- P5 设置 ---------------- */
static void set_item(lv_obj_t *p, int x, int y, const char *name, const char *val)
{
    box_bd(p, x, y, 168, 59, C_CARD, C_LINE, 8);
    text(p, name, x + 12, y + 9, &font_14, C_T1);
    text(p, val, x + 12, y + 32, &font_12, C_T3);
}

static lv_obj_t *build_settings(void)
{
    lv_obj_t *s = new_screen();
    status_bar(s, "23:14", "11/30 周一", "USB 5G", "20.7W", 0);

    set_item(s, 20,  32, "语言",     "简体中文");
    set_item(s, 196, 32, "WiFi",     g_wifi_connected ? "已连接" : "未设置");
    {
        char wb[32];
        snprintf(wb, sizeof(wb), "%s · %s", g_city, g_ip_auto ? "自动" : "手动");
        set_item(s, 372, 32, "天气位置", wb);
    }
    set_item(s, 20,  99, "端口状态", "6 口 · 实时");
    {
        char bp[8];
        snprintf(bp, sizeof(bp), "%d%%", bright_pct());
        set_item(s, 196, 99, "显示与亮度", bp);
    }
    set_item(s, 372, 99, "关于",     "v0.9.0");

    page_dots(s, 4);
    return s;
}


/* ---------------- 子页：语言 ---------------- */


static lv_obj_t *build_lang(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "语言", NULL, 0);

    lv_obj_t *zh = pill_btn(s, 20, 40, 104, 30, "简体中文",
                            0x1B2733, 0x33566F, 0x9CCBF0);
    /* 当前就是简体中文，不需要可点；保留高亮态即可 */
    (void)zh;

    /* English 暂不提供：所有页面文案仍是中文，按钮如果可点就是一个会骗人的开关。
     * 用 LV_STATE_DISABLED：变灰 + 不派发 CLICKED，与「不可用」的视觉习惯一致。 */
    lv_obj_t *en = pill_btn(s, 132, 40, 104, 30, "English",
                            0x141519, 0x262A31, 0x555B64);
    lv_obj_add_state(en, LV_STATE_DISABLED);

    row2(s, 84, "当前语言", "简体中文", C_T1, 1, &fontb_12);
    text(s, "更多语言将在后续版本提供", 20, 122, &font_12, C_T3);
    return s;
}


/* ---------------- 子页：WiFi ---------------- */
/* ---------------- 子页：WiFi（配网入口） ---------------- */
static lv_obj_t *build_wifi_page(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "WiFi", g_wifi_connected ? "已连接" : "未设置", C_T3);

    /* V0.20：用户要求"SSID 选择 + 密码输入都统一到手机"。
     * 设备屏 560×170 放不下全键盘，也不该在屏上输密码；
     * 真机 netwifi 的 HTTP 配网页本来就有 SSID 扫描 + 密码 + 开机 MAC，
     * 所以设备屏只做状态展示和入口引导，不再提供"设备屏扫描"。 */
    text(s, "当前网络", 20, 40, &font_12, C_T2);
    if (g_wifi_connected) {
        wifi(s, 404, 38, 4, C_GREEN, 0x3C424B, 12);
        text_r(s, "Home-5G", 20, 40, &fontb_12, C_T1);
    } else {
        wifi_off(s, 400, 38, 12);
        text_r(s, "未连接", 20, 40, &fontb_12, 0xF0C572);
    }
    hline(s, 20, 58, 520, 0x1E2228);

    row2(s, 64, "地址", g_wifi_connected ? "192.168.1.42" : "—",
         C_T1, 1, &fontb_12);
    row2(s, 90, "状态", g_wifi_connected ? "已连接 · 信号好" : "还没设置网络",
         g_wifi_connected ? 0x7FE0B0 : 0xF0C572, 0, &fontb_12);

    lv_obj_t *b1 = pill_btn(s, 20,  116, 210, 28,
                            g_prov_on ? "配对中 · 点此查看配对码" : "打开热点，用手机设置",
                            0x1B2733, 0x33566F, 0x9CCBF0);
    lv_obj_add_flag(b1, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b1, act_cb_prov, LV_EVENT_CLICKED, NULL);

    lv_obj_t *b2 = pill_btn(s, 242, 116, g_forget_arm ? 150 : 100, 28,
                            g_forget_arm ? "再点一次，确认忘记" : "忘记网络",
                            g_forget_arm ? 0x3A1E19 : 0x241413,
                            C_RED_B, 0xFFB4A6);
    lv_obj_add_flag(b2, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(b2, act_cb_forget, LV_EVENT_CLICKED, NULL);

    if (g_forget_arm) {
        /* 确认态：明确告诉用户后果，并说明不点会自动取消 */
        box_bd(s, 396, 116, 144, 28, 0x241413, C_RED_B, 6);
        text(s, "需重新用手机设置", 406, 122, &font_12, 0xFFB4A6);
    }
    text(s, g_forget_arm ? "3 秒内没有再次点击会自动取消"
         : "热点只在本页打开时开启，离开后自动关闭", 20, 152, &font_12, C_T3);
    return s;
}

/* 扫描结果：对应固件 netwifi_scan() 返回的 AP 列表。
 * 设备屏只负责「选 SSID」；密码输入在手机配网页，见 build_wifi_prov()。 */
typedef struct { const char *ssid; int rssi; int lock; } ap_t;
static const ap_t s_aps[3] = {
    { "Home-5G",     -42, 1 },
    { "Office-2.4G", -61, 1 },
    { "CMCC-Guest",  -73, 0 },
};

static lv_obj_t *build_wifi_scan(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "选择网络", "3 个可用", 0x7FE0B0);

    for (int i = 0; i < 3; i++) {
        int y   = 36 + i * 32;
        int sel = (i == 0);
        box_bd(s, 20, y, 520, 29, sel ? 0x17222E : C_CARD,
               sel ? 0x33566F : 0x1E2228, 5);
        text(s, s_aps[i].ssid, 32, y + 5, &font_14, C_T1);
        text(s, s_aps[i].lock ? "需要密码" : "无密码", 240, y + 8, &font_12, C_T3);
        int lv = (s_aps[i].rssi > -55) ? 4 : (s_aps[i].rssi > -68) ? 3 : 2;
        wifi(s, 400, y + 8, lv, C_GREEN, 0x3C424B, 12);
        /* 不给 dBm 数值：用户看不懂，强弱已由右侧四格表达 */
        text_r(s, lv >= 4 ? "信号很好" : (lv == 3 ? "信号一般" : "信号较弱"),
               32, y + 8, &font_12, C_T3);
    }
    pill_btn(s, 20,  136, 88,  26, "返回", 0x16181D, 0x2C3037, 0xCFD3D9);
    pill_btn(s, 116, 136, 150, 26, "下一步：手机输密码", 0x1B2733, 0x33566F, 0x9CCBF0);
    return s;
}

/* SoftAP 配网引导：设备开 AP，手机浏览器在 192.168.4.1 选 SSID + 输密码。
 * 规格 §4.2：屏上不做键盘输入，也不放二维码（170px 高放不下可扫码的码），
 * 改为直接把要输的地址放大显示，避免"扫不出来的假码"误导用户。 */
static lv_obj_t *build_wifi_prov(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "用手机设置", PROV_AP_SSID, C_T3);

    /* 配对码是这一页的视觉主体：真机取 netwifi_get_pair_code()。
     * 四位数字用 34px 粗体、字距拉开，手机用户隔着一段距离也能看清。 */
    text(s, "在手机页面输入这 4 位数字", 20, 38, &font_12, C_T3);
    {
        /* fontb_34 只有 ASCII，数字一定有字形 */
        lv_obj_t *code = text(s, g_pair_code, 20, 54, &fontb_34, 0x7FE0B0);
        (void)code;
        /* 右侧三步流程，与配对码同一块区域 */
        text(s, "1  连接热点 " PROV_AP_SSID, 214, 40, &font_12, C_T2);
        text_r(s, g_prov_on ? "等待手机接入…" : "热点已关闭", 20, 40, &font_12, 0xF0C572);
        text(s, "2  手机打开 192.168.4.1，填 WiFi 密码和这 4 位数字", 214, 60, &font_12, C_T2);
        text(s, "3  保存后设备自动连接 WiFi，热点关闭", 214, 78, &font_12, C_T2);

        hline(s, 20, 104, 520, 0x1E2228);

        text(s, "离开本页会关闭热点并作废这个配对码", 20, 112, &font_12, C_T3);
        text(s, "5 分钟内没有手机连上，配对码会自动更换", 20, 130, &font_12, C_T3);
    }
    return s;
}


/* ---------------- 子页：天气位置 ---------------- */
static lv_obj_t *build_weather(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "天气位置", g_city, 0x7FE0B0);

    /* 第一行：自动定位开关。开关只是绘制，热区盖住右侧整块（含"开启/关闭"文字），
     * 否则用户点开关完全没反应 — 这是之前"点不了"的直接原因。 */
    text(s, "自动定位", 20, 44, &font_14, C_T1);
    /* 开着自动定位时，直接把这个开关定位到哪儿写出来 ——
     * 只说"开启"，用户没法确认它到底把他定位到了哪个城市。 */
    if (g_ip_auto) {
        char loc[48];
        snprintf(loc, sizeof(loc), "开启 · 已定位到 %s", g_city);
        text(s, loc, 132, 46, &font_12, 0x7FE0B0);
    } else {
        text(s, "关闭", 132, 46, &font_12, C_T3);
    }
    switch_ctl(s, 506, 42, g_ip_auto, C_GREEN);
    hit_area_quiet(s, 462, 34, 84, 32, act_cb_ipauto, 0);   /* 开关本身会变，别再叠亮底 */

    hline(s, 20, 72, 520, 0x1E2228);

    /* 第二行：选择城市。整行（含右侧 chevron）都可点，而不是只有文字才有反应。 */
    text(s, "选择城市", 20, 84, &font_14, C_T1);
    text(s, g_city, 132, 86, &font_12, 0x7FE0B0);
    chevron(s, 512, 85, 0x5A616B);
    hit_area(s, 14, 74, 532, 34, act_cb_citypage, 0);

    hline(s, 20, 112, 520, 0x1E2228);

    {
        char cur[48];
        snprintf(cur, sizeof(cur), "当前：%s · %s", g_city, g_ip_auto ? "自动定位" : "手动选择");
        text(s, cur, 20, 120, &font_12, C_T2);
    }
    text(s, g_ip_auto ? "定位失败时会保持当前城市" : "点「选择城市」可随时切换",
         20, 142, &font_12, C_T3);
    return s;
}


/* ---------------- 子页：选择城市（省 / 市 两级） ---------------- */
/* ---- 城市：省份列表可滚动 ----
 * 左列 12 个省/直辖市放在一个可滚动的容器里（原来只画 4 个静态字，
 * 写着"上下滑"却根本不能滑 —— 用户会反复滑、以为坏了）。
 */

/* 左列分两组，用一个分隔标题隔开：直辖市 4 个 + 省份若干。
 * 「直辖市」单独成组比混在省份里更符合直觉（用户是按行政区划记的）。 */
/* ---- 城市：目录式两级结构 ----
 * 左栏是**分类目录**，不是城市本身：
 *     直辖市        ← 一个分类
 *     浙江省        ← 一个分类
 *     广东省
 *     ...
 * 点「直辖市」，右栏列出 北京/上海/天津/重庆；
 * 点「浙江省」，右栏列出 杭州/宁波/温州...
 *
 * 这就是「直辖市→北京 上海…、浙江省→杭州 宁波…」的意思：
 * 直辖市是**与省份平级的一个分类**，而不是把 4 个直辖市拆成 4 条并列。
 */
#define REGION_N 11

static const char *const g_region_list[REGION_N] = {
    "直辖市",
    "浙江省", "江苏省", "广东省", "四川省", "湖北省",
    "湖南省", "福建省", "山东省", "陕西省", "云南省",
};

/* 每个分类下的城市。直辖市这个分类下有 4 个市；省份分类下是该省的城市。 */
#define MAX_CITY_OF_REGION 12
static const char *const g_city_of_region[REGION_N][MAX_CITY_OF_REGION] = {
    /* 直辖市：右栏并列 4 个 */
    { "北京", "上海", "天津", "重庆" },
    /* 浙江省 */
    { "杭州", "宁波", "温州", "绍兴", "嘉兴", "金华",
      "台州", "湖州", "衢州", "丽水", "舟山" },
    /* 江苏省 */
    { "南京", "苏州", "无锡", "常州", "徐州", "南通",
      "扬州", "镇江", "盐城", "淮安", "泰州", "宿迁" },
    /* 广东省 */
    { "广州", "深圳", "东莞", "佛山", "珠海", "中山",
      "惠州", "汕头", "江门", "湛江", "肇庆", "清远" },
    /* 四川省 */
    { "成都", "绵阳", "德阳", "宜宾", "泸州", "南充",
      "乐山", "自贡", "内江", "达州" },
    /* 湖北省 */
    { "武汉", "宜昌", "襄阳", "荆州", "黄石", "十堰",
      "孝感", "荆门", "鄂州", "咸宁" },
    /* 湖南省 */
    { "长沙", "株洲", "湘潭", "衡阳", "岳阳", "常德",
      "郴州", "益阳", "永州", "邵阳" },
    /* 福建省 */
    { "福州", "厦门", "泉州", "漳州", "莆田", "龙岩",
      "三明", "南平", "宁德" },
    /* 山东省 */
    { "济南", "青岛", "烟台", "潍坊", "临沂", "淄博",
      "济宁", "泰安", "威海", "德州" },
    /* 陕西省 */
    { "西安", "宝鸡", "咸阳", "渭南", "延安", "汉中",
      "榆林", "安康", "商洛" },
    /* 云南省 */
    { "昆明", "曲靖", "玉溪", "大理", "丽江", "红河",
      "文山", "普洱", "保山" },
};

/* 默认停在"广东省"（广州属于它）。下标见上表：无 arrow */
#define REGION_DEFAULT 3

static int g_prov_idx = REGION_DEFAULT;      /* 当前选中的分类 */
static int g_city_just_picked = -1;          /* 刚点过的城市下标，用于确认反馈 */
static lv_obj_t *s_city_list;               /* 城市页左栏滚动容器 */
/* 重建城市页时要保留的滚动位置。
 * 为什么不用窗口层通用的"遍历找可滚容器"：实测取不到（keep_y 恒为 0），
 * 且这个需求只属于城市页的左栏，放在这里最直接。
 * 语义是"一次性"：build_city 恢复后立刻清零，下次真正进入时从头开始。 */
static int32_t   g_city_keep_scroll;
static const char *g_pending_city;           /* 待提交的城市名：确认动画结束后才生效 */

static lv_obj_t *build_city(void)
{
    lv_obj_t *s = new_screen();
    char hd[32];
    snprintf(hd, sizeof(hd), "当前 %s", g_city);
    chrome(s, "选择城市", hd, 0x7FE0B0);

    /* ---- 左栏：分类目录（直辖市 / 浙江省 / 江苏省 / 广东省 …）---- */
    lv_obj_t *pl = lv_obj_create(s);
    lv_obj_set_pos(pl, 12, 38);
    /* 高度取整数行：行高 21 + 行距 1，可视 5 行 = 21*5 + 1*4 + pad 3*2 = 115 */
    lv_obj_set_size(pl, 148, 115);
    lv_obj_set_style_bg_color(pl, lv_color_hex(0x14161A), 0);
    lv_obj_set_style_bg_opa(pl, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pl, 0, 0);
    lv_obj_set_style_radius(pl, 6, 0);
    lv_obj_set_style_pad_all(pl, 3, 0);
    lv_obj_set_style_pad_row(pl, 1, 0);
    lv_obj_set_flex_flow(pl, LV_FLEX_FLOW_COLUMN);
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(pl, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(pl, LV_SCROLLBAR_MODE_AUTO);
    /* 惯性 + 弹性 + MOMENTUM 记号：见 disable_scroll() 的说明，
     * 窗口层靠这个标志识别"这个容器要滚"，不会把它关掉。 */
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_add_flag(pl, LV_OBJ_FLAG_SCROLL_ELASTIC);
    s_city_list = pl;

    for (int i = 0; i < REGION_N; i++) {
        int on = (i == g_prov_idx);
        lv_obj_t *row = box_bd(pl, 0, 0, 140, 21,
                               on ? 0x1B2A24 : 0x14161A,
                               on ? 0x2B5C46 : 0x14161A, 4);
        lv_obj_set_width(row, 140);
        /* 行对象不能抢滚动手势，否则手指在行上滑时列表纹丝不动 */
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_GESTURE_BUBBLE);

        text(row, g_region_list[i], 10, 3, &font_12, on ? 0x7FE0B0 : C_T2);
        click_to(row, act_cb_prov_pick, i);
    }

    /* ---- 右栏：所选分类下的城市 ----
     * 直辖市分类有 4 个（北京/上海/天津/重庆），省份分类有 9~12 个。 */
    for (int i = 0; i < MAX_CITY_OF_REGION; i++) {
        /* 二维数组只显式列前几项时，其余是**零初始化的 NULL**，不是空串。
         * 直接 nm[0] 会崩，必须两个都判。 */
        const char *nm = g_city_of_region[g_prov_idx][i];
        if (!nm || !nm[0]) continue;

        int cx = 172 + (i % 3) * 126;
        int cy = 38 + (i / 3) * 28;
        int on = (strcmp(g_city, nm) == 0);
        lv_obj_t *c = box_bd(s, cx, cy, 120, 24, on ? 0x1B2A24 : C_CARD,
                             on ? 0x2B5C46 : C_LINE, 6);
        text_c(s, nm, cx, cy + 5, 120, 14, &font_12, on ? 0x7FE0B0 : C_T2);
        click_to(c, act_cb_city, i);
    }

    /* 恢复上次的滚动位置（点省份后重建时不跳回顶部）。
     * 必须 update_layout：容器刚建好时内容高度还是 0，
     * 此时 scroll_to_y 会被当成"没有可滚范围"而忽略。 */
    if (g_city_keep_scroll > 0) {
        lv_obj_update_layout(pl);
        lv_obj_scroll_to_y(pl, g_city_keep_scroll, LV_ANIM_OFF);
        g_city_keep_scroll = 0;
    }

    /* 刚点过的城市：整格高亮 + 亮绿边框 */
    if (g_city_just_picked >= 0) {
        int i = g_city_just_picked;
        const char *nm = g_city_of_region[g_prov_idx][i];
        if (nm && nm[0]) {
            int cx = 172 + (i % 3) * 126;
            int cy = 38 + (i / 3) * 28;
            box_bd(s, cx, cy, 120, 24, 0x1B2A24, 0x3ECF8E, 6);
            text_c(s, nm, cx, cy + 5, 120, 14, &font_12, 0x7FE0B0);
        }
    }
    return s;
}


/* ---------------- 子页：显示与亮度 ---------------- */
static lv_obj_t *build_bright(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "显示与亮度", NULL, 0);

    text(s, "亮度", 14, 40, &font_12, C_T2);
    text(s, "8 档可调", 52, 40, &font_12, C_T3);

    /* 8 个方块就是 8 档：i <= g_bright 的格子亮，点任意一格直接跳到该档。
     * 之前这里是 `box(... i < 5 ? 亮 : 暗 ...)` —— 硬编码 5 格亮，而且没有任何
     * 点击绑定，所以整条滑条看着像控件却完全点不动。 */
    for (int i = 0; i < 8; i++) {
        int on = (i <= g_bright);
        lv_obj_t *cell = box(s, 14 + i * 57, 62, 54, 22,
                             on ? 0xD9DEE5 : 0x22262C, 3);
        lv_obj_add_flag(cell, LV_OBJ_FLAG_CLICKABLE);
        make_pressable(cell);
        lv_obj_add_event_cb(cell, act_cb_bright, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }
    {
        char pct[8];
        snprintf(pct, sizeof(pct), "%d%%", bright_pct());
        text_r(s, pct, 14, 64, &fontb_14, C_T1);
    }

    hline(s, 14, 96, 532, 0x1A1E25);
    text(s, "夜间自动降亮", 14, 102, &font_12, C_T2);
    text_r(s, "22:00–07:00 降到 25%", 14, 102, &font_12, 0x7FE0B0);

    hline(s, 14, 122, 532, 0x1A1E25);
    /* 自动息屏：4 档 chip，可点切换。原来只有一行静态文字，看着像设置项却点不动。 */
    static const char *const offlab[4] = { "5 分钟", "10 分钟", "30 分钟", "永不" };
    text(s, "自动息屏", 14, 128, &font_12, C_T2);
    for (int i = 0; i < 4; i++) {
        int x = 302 + i * 60;
        int on = (i == g_off_idx);
        lv_obj_t *c = box_bd(s, x, 122, 56, 22,
                             on ? 0x17222E : C_CARD,
                             on ? 0x33566F : C_LINE, 6);
        text_c(s, offlab[i], x, 125, 56, 16, &font_12, on ? 0x9CCBF0 : C_T2);
        click_to(c, act_cb_off, i);
    }

    hline(s, 14, 146, 532, 0x1A1E25);
    text(s, "调亮后立即生效 · 电脑离线时才会自动息屏", 14, 152, &font_12, C_T3);
    return s;
}

/* ---------------- 子页：端口状态（V1.7 只读） ----------------
 * ESP32 不再控制端口电源：6 路 CH217A 的 EN# 由 CH637W PWREN# 组级直驱。
 * 这里没有开关、没有断电/恢复按钮，只有只读状态文字。
 */
static void port_ro(lv_obj_t *p, int x, int y, const char *no, const char *amp,
                    const char *st, uint32_t dotcol, uint32_t stcol)
{
    lv_obj_t *c = box_bd(p, x, y, 248, 30, C_CARD, C_LINE, 7);
    text(c, no, 12, 7, &fontb_12, C_T1);
    dot(c, 38, 12, 6, dotcol);
    text(c, amp, 52, 7, &font_12, C_T2);
    lv_obj_t *t = text(c, st, 0, 7, &fontb_12, stcol);
    lv_obj_align(t, LV_ALIGN_TOP_RIGHT, -10, 7);
}


static lv_obj_t *build_portpower(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "端口状态", "6 口 · 实时", 0x7FE0B0);

    port_ro(s, 20,  36,  "1#", "1.21 A · 5G",    "供电中",   C_GREEN, C_T2);
    port_ro(s, 292, 36,  "2#", "1.37 A · 480M",  "供电中",   C_GREEN, C_T2);
    port_ro(s, 20,  70,  "3#", "0.15 A · 12M",   "供电中",   C_GREEN, C_T2);
    port_ro(s, 292, 70,  "4#", "空闲",           "空闲",     C_IDLE,  C_T3);
    port_ro(s, 20,  104, "5#", "1.48 A · 5G",    "疑似过载", C_AMBER, C_AMBER);
    port_ro(s, 292, 104, "6#", "0.05 A · 1.5M",  "供电中",   C_GREEN, C_T2);

    hline(s, 20, 138, 520, 0x1E2228);
    text(s, "6 口合计", 20, 146, &font_12, C_T3);
    text_r(s, "4.26 A · 20.7 W", 20, 145, &fontb_12, C_T1);
    return s;
}


/* ---------------- 子页：关于 ---------------- */
static lv_obj_t *build_about(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "关于", "v0.9.0", C_T3);

    row2l(s, 36,  "型号",  "USB3-HUB-7P",           C_T1, 1, &fontb_12);
    row2l(s, 62,  "版本",  "v0.9.0 · 2026年12月1日",  C_T1, 1, &fontb_12);
    row2l(s, 88,  "接口",  "USB 3.0 · 7 口",         C_T1, 1, &fontb_12);

    /* 固件更新入口：替换原来的"运行时长"，点进去是 OTA 页 */
    text(s, "检查更新", 20, 120, &font_12, C_T3);
    /* 三段的 y 必须相同：早先 v0.9.0 在 117、提示在 120，粗体与常规体基线差 3px，
     * 看起来就是"文字不在同一行"。同字号同 y 即同基线，别再手调。 */
    text(s, "有新版本 v1.1.0", 92, 118, &font_12, 0x7FE0B0);
    chevron(s, 196, 120, C_T3);   /* 跟在提示文字后，别压到右下角"恢复出厂"说明 */

    /* 整行做成热区：点"固件更新"进 OTA 页（原来只是文字，点了没反应） */
    lv_obj_t *uh = lv_obj_create(s);
    lv_obj_set_pos(uh, 14, 110);
    lv_obj_set_size(uh, 266, 32);
    lv_obj_set_style_bg_opa(uh, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(uh, 0, 0);
    lv_obj_set_style_pad_all(uh, 0, 0);
    lv_obj_remove_flag(uh, LV_OBJ_FLAG_SCROLLABLE);
    click_to(uh, act_cb_upd_page, 0);

    /* 「模拟疑似限流」是测试用入口，默认不给用户看：
     * 连点「型号」5 次解锁后才出现（见 act_cb_demo_tap）。 */
    if (g_demo_unlocked) {
        lv_obj_t *d = pill_btn(s, 380, 44, 166, 28, "模拟过载提醒",
                               0x241413, C_RED_B, 0xFFB4A6);
        click_to(d, act_cb_fault, 0);
    }
    /* 不可逆操作：进度条用红色，与「忘记网络」的危险色一致 */
    hold_btn(s, 380, g_demo_unlocked ? 80 : 58, 166, 28, "长按 2 秒，恢复出厂", "已恢复",
             2000, 0x16181D, 0x2C3037, 0xCFD3D9, C_RED, ACT_FACTORY_RESET, 0);

    /* 隐藏手势热区：盖住「型号」那一行，连点 5 次解锁 */
    lv_obj_t *mh = lv_obj_create(s);
    lv_obj_set_pos(mh, 14, 32);
    lv_obj_set_size(mh, 350, 28);
    lv_obj_set_style_bg_opa(mh, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(mh, 0, 0);
    lv_obj_set_style_pad_all(mh, 0, 0);
    lv_obj_remove_flag(mh, LV_OBJ_FLAG_SCROLLABLE);
    click_to(mh, act_cb_demo_tap, 0);
    return s;
}


/* ---------------- 子页：固件更新（OTA） ---------------- */
typedef enum { UPD_LATEST, UPD_AVAIL, UPD_DOWNLOADING, UPD_FAILED } upd_kind_t;

/* 圆底 + 符号：0 勾 / 1 下箭头 / 2 感叹号 */
static void upd_icon(lv_obj_t *p, int x, int y, int d, uint32_t bg, uint32_t fg, int kind)
{
    dot(p, x, y, d, bg);
    if (kind == 0) {
        lv_point_precise_t pts[3] = {
            { x + d * 26 / 100, y + d * 52 / 100 },
            { x + d * 44 / 100, y + d * 70 / 100 },
            { x + d * 76 / 100, y + d * 32 / 100 },
        };
        polyline(p, pts, 3, 2, fg, 1);
    } else if (kind == 1) {
        vline(p, x + d / 2, y + d * 22 / 100, d * 38 / 100, fg);
        lv_point_precise_t pts[3] = {
            { x + d * 28 / 100, y + d * 50 / 100 },
            { x + d * 50 / 100, y + d * 72 / 100 },
            { x + d * 72 / 100, y + d * 50 / 100 },
        };
        polyline(p, pts, 3, 2, fg, 1);
    } else {
        vline(p, x + d / 2, y + d * 24 / 100, d * 34 / 100, fg);
        dot(p, x + d / 2 - 1, y + d * 68 / 100, 3, fg);
    }
}

static lv_obj_t *build_update(upd_kind_t kind)
{
    lv_obj_t *s = new_screen();
    chrome(s, "检查更新", "v0.9.0", C_T3);

    switch (kind) {
    case UPD_LATEST:
        box_bd(s, 14, 46, 532, 84, C_CARD, C_LINE, 8);
        upd_icon(s, 26, 64, 30, 0x14251C, 0x7FE0B0, 0);
        text(s, "已是最新版本", 68, 56, &font_16, C_T1);
        text(s, "当前 v0.9.0 · 上次检查 2 分钟前", 68, 86, &font_12, C_T3);
        {
            lv_obj_t *b = pill_btn(s, 428, 68, 106, 30, "重新检查",
                                   0x16181D, 0x2C3037, 0xCFD3D9);
            lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(b, act_cb_upd, LV_EVENT_CLICKED, (void *)(intptr_t)2);
        }
        break;

    case UPD_AVAIL: {
        /* 旧版：主按钮在右上 (404,44)、"稍后"是裸文字飘在 (458,84)，
         * 两个动作既不对齐也不同级，所以看着乱。
         * 新版：卡片加高到 78，两个按钮在右下并排，次要左、主要右。 */
        box_bd(s, 14, 46, 532, 88, 0x121E17, 0x24503C, 8);
        upd_icon(s, 26, 66, 30, 0x1B3A2C, 0x7FE0B0, 1);
        text(s, "发现新版本 v1.1.0", 68, 54, &font_16, 0x7FE0B0);
        text(s, "端口状态显示更清楚，待机更省电", 68, 84, &font_12, C_T2);

        lv_obj_t *later = pill_btn(s, 316, 94, 92, 26, "稍后",
                                   0x16181D, 0x2C3037, 0xCFD3D9);
        lv_obj_add_flag(later, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(later, act_cb_upd, LV_EVENT_CLICKED, (void *)(intptr_t)0);

        lv_obj_t *now = pill_btn(s, 416, 94, 116, 26, "立即更新",
                                 0x1B2733, 0x33566F, 0x9CCBF0);
        lv_obj_add_flag(now, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(now, act_cb_upd, LV_EVENT_CLICKED, (void *)(intptr_t)1);
        break;
    }

    case UPD_DOWNLOADING:
        box_bd(s, 14, 46, 532, 84, C_CARD, C_LINE, 8);
        text(s, "正在下载 v1.1.0", 26, 54, &font_14, C_T1);
        text_r(s, "42%", 26, 52, &fontb_14, 0x7FE0B0);
        box(s, 26, 84, 508, 8, 0x21252B, 4);
        box(s, 26, 84, 508 * 42 / 100, 8, C_GREEN, 4);
        text(s, "1.2 MB / 2.9 MB · 约 4 秒", 26, 98, &font_12, C_T3);
        text_r(s, "请勿断电", 26, 98, &font_12, 0xF0C572);
        break;

    case UPD_FAILED:
        box_bd(s, 14, 46, 532, 84, 0x1D1412, 0x4A2723, 8);
        upd_icon(s, 26, 64, 30, 0x3A1E19, 0xFFB4A6, 2);
        text(s, "检查失败", 68, 54, &font_16, 0xFFB4A6);
        text(s, "网络不可用，请检查 WiFi 后重试", 68, 86, &font_12, C_T2);
        {
            lv_obj_t *b = pill_btn(s, 428, 68, 106, 30, "重试",
                                   0x16181D, 0x2C3037, 0xCFD3D9);
            lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(b, act_cb_upd, LV_EVENT_CLICKED, (void *)(intptr_t)2);
        }
        break;
    }

    /* V0.22：删除「自动检查更新」整块。
     * ① 固件更新与端口连接无关 —— ESP32 只读 CH637W，OTA 走它自己的 WiFi，
     *    原来那句"仅联网且端口空闲时"本身就是错的；换成一个用户真正关心的事实。
     * ② 用户要求去掉自动检查，更新只在点「重新检查」时发生。 */
    text(s, "更新不影响端口供电，可随时进行", 14, 150, &font_12, C_T3);
    return s;
}


/* ---------------- 异常提示页（V1.7：只读告警，无恢复/忽略按钮） ---------------- */
/* 固件更新页当前显示哪个状态。open_sub() 只接受无参 builder，
 * 所以用一个静态变量 + 无参包装。 */
static upd_kind_t g_upd_kind = UPD_AVAIL;
static lv_obj_t *build_update_cur(void) { return build_update(g_upd_kind); }

static lv_obj_t *build_fault(void)
{
    lv_obj_t *s = new_screen();
    chrome(s, "异常提示", "1 项提示", C_AMBER);

    box_bd(s, 14, 40, 374, 76, 0x1D1412, 0x4A2723, 8);
    tri(s, 24, 50, 0xFFB4A6);
    text(s, "5# 口疑似过载", 46, 48, &font_14, 0xFFB4A6);
    text(s, "最高 1.48 A，上限 1.50 A", 46, 72, &font_12, 0xC2A6A0);
    text(s, "电流已接近上限，可能是线缆或设备问题", 46, 92, &font_12, C_T3);

    /* V1.7：删除「最近事件」演示假数据（没有事件环形缓冲实现），
     * 与 HTML 原型保持一致：本页只有异常卡 + 右侧只读说明卡，无任何执行器 */

    /* 右侧改为只读说明卡：V1.7 起没有任何可点与可执行的恢复动作 */
    box_bd(s, 400, 40, 146, 76, C_CARD, C_LINE, 8);
    /* 卡片 40..116 高 76，四行按 17px 行距排，末行留 6px 余量（原来 104 起步压到边框上） */
    text(s, "建议", 412, 45, &fontb_12, C_T1);
    text(s, "把设备拔下再插上", 412, 62, &font_12, C_T2);
    text(s, "或换一根数据线", 412, 79, &font_12, C_T3);
    text(s, "仍异常请联系售后", 412, 96, &font_12, C_T3);
    return s;
}

/* ---------------- 渲染与导出 ---------------- */
/* ---------------- 对象统计（评估内存/重绘开销用） ---------------- */
static int count_obj(lv_obj_t *o)
{
    int n = 1;
    uint32_t c = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < c; i++) n += count_obj(lv_obj_get_child(o, i));
    return n;
}

static uint32_t g_px_drawn;      /* 本次刷新累计绘制的像素数（评估重绘量） */

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    g_px_drawn += (uint32_t)lv_area_get_width(area) * lv_area_get_height(area);
    int w = lv_area_get_width(area);
    int h = lv_area_get_height(area);
    uint16_t *src = (uint16_t *)px_map;
    for (int y = 0; y < h; y++)
        memcpy(&fb[(area->y1 + y) * W + area->x1], &src[y * w], w * 2);
    lv_display_flush_ready(disp);
}

/* ---------------- 手机桌面式分页 shell ----------------
 * g_root (screen 560x170)
 *   ├─ g_pages (3360x170, x = -off)      ← 只有这一层动
 *   │    └─ page[0..5] 各 560x170, x=i*560
 *   ├─ g_dots  (560x170 透明)            ← 页码点常驻
 *   └─ g_header(560x30 不透明)           ← 状态栏常驻，后创建盖住内容层自带的状态条
 *
 * 规则：状态栏固定不动；只有停在待机页时，状态栏其余元素隐藏、只留 WiFi 图标。
 * 现有 15 个 build_xxx() 仍用绝对屏幕坐标，靠 g_parent 复用，不需要改坐标。
 */
#define SHELL_PAGES 6

static lv_obj_t *g_root, *g_pages, *g_header, *g_dots;
static lv_obj_t *g_page_obj[SHELL_PAGES];

static lv_obj_t *(*const s_builders[SHELL_PAGES])(void) = {
    build_idle,       /* 0 待机（最左，类似负一屏） */
    build_ports,      /* 1 端口总览 */
    build_wave,       /* 2 波形 */
    build_perf,       /* 3 主机性能 */
    build_wol,        /* 4 远程开机 */
    build_settings,   /* 5 设置 */
};

static lv_obj_t *shell_layer(lv_obj_t *parent, int w, int h, int opaque)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(o, opaque ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static void shell_header(int on_idle)
{
    lv_obj_clean(g_header);
    if (on_idle) {
        /* 待机页：时间/日期/上行徽标/异常角标全部隐藏，只保留 WiFi 图标 + 功率。
         * 功率必须画在这一层：它属于常驻状态栏。
         * 早先把它留在 build_idle() 的页面坐标里（y=42），而 WiFi 在状态栏 y=8，
         * 两者差了 30px 不同行；而且页面会随翻页平移，功率会跟着漂走。 */
        g_hdr_has_alert = 0;                 /* 待机页没有角标，不响应顶部点击 */
        wifi_off(g_header, 486, 8, 12);
        /* 功率必须与普通页同源：V1.7 定义 total_w == port_w（6 口设备合计），
         * 同一台设备不会因为翻到待机页就变成另一个值。
         * 早期这里写 "3.2W" 表示"待机自耗"，但系统自耗按定义不在测量范围内。 */
        text_r(g_header, "20.7W", 12, 7, &fontb_12, C_T3);
        disable_child_clicks(g_header);
        return;
    }
    g_hdr_has_alert = 1;
    status_bar(g_header, "23:14", "11/30 周一", "USB 5G", "20.7W", 1);
    hline(g_header, 0, 29, W, 0x1C2027);
    disable_child_clicks(g_header);          /* 让整层接管点击 */
}

static void shell_dots(int page)
{
    lv_obj_clean(g_dots);
    if (page == 0) return;                 /* 待机页无页码点 */

    /* 5 个内容页各占一个固定槽位，当前页那个槽画成胶囊、其余画圆点。
     * 关键：胶囊必须画在「当前页对应的槽位」上。
     * 早先的写法把胶囊固定在 x=252，只是把当前页对应的圆点不画 ——
     * 结果看起来像"左边那个长条永远是当前页"，与真实页码不符。 */
    enum { N = SHELL_PAGES - 1, STEP = 12, PILL_W = 14, PILL_H = 4, DOT_D = 4 };
    const int cy    = 164;                            /* 槽中心 y */
    const int total = (N - 1) * STEP + PILL_W;
    const int x0    = (W - total) / 2 + PILL_W / 2;    /* 第 0 个槽的中心 */

    for (int i = 0; i < N; i++) {
        int cx = x0 + i * STEP;
        if (i == page - 1) {
            box(g_dots, cx - PILL_W / 2, cy - PILL_H / 2,
                PILL_W, PILL_H, C_DOT_ON, PILL_H / 2);
        } else {
            dot(g_dots, cx - DOT_D / 2, cy - DOT_D / 2, DOT_D, C_DOT_OFF);
        }
    }
}

static void shell_build(void)
{
    g_shell_mode = 1;

    g_root = lv_obj_create(NULL);
    lv_obj_set_size(g_root, W, H);
    lv_obj_set_style_bg_color(g_root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(g_root, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(g_root, 0, 0);
    lv_obj_remove_flag(g_root, LV_OBJ_FLAG_SCROLLABLE);

    g_pages = shell_layer(g_root, W * SHELL_PAGES, H, 0);
    /* 超出的页由 screen 自身 clip 到 560x170，正好形成"只显示当前窗口" */

    for (int i = 0; i < SHELL_PAGES; i++) {
        g_parent = g_pages;
        g_page_obj[i] = s_builders[i]();
        lv_obj_set_pos(g_page_obj[i], i * W, 0);
    }
    g_parent = NULL;

    /* 常驻层后创建 → Z 序在内容层之上 */
    g_dots   = shell_layer(g_root, W, H, 0);
    g_header = shell_layer(g_root, W, 30, 1);
    lv_obj_add_flag(g_header, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(g_header, header_click_cb, LV_EVENT_CLICKED, NULL);
}

/* off = 内容层向左平移像素；page = 松手后吸附到的页号 0..5 */
static void shell_offset(int off, int page)
{
    lv_obj_set_x(g_pages, -off);
    shell_header(page == 0 && off == 0);
    shell_dots(page);
}

static void dump_ppm(const char *name, lv_obj_t *root)
{
    char path[128];
    snprintf(path, sizeof(path), "out/%s.ppm", name);
    FILE *f = fopen(path, "wb");
    if (!f) { printf("cannot write %s\n", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t p = fb[i];
        fputc((((p >> 11) & 0x1F) * 255) / 31, f);
        fputc((((p >> 5)  & 0x3F) * 255) / 63, f);
        fputc(((p & 0x1F) * 255) / 31, f);
    }
    fclose(f);
    printf("wrote %-10s objects=%-3d  first-frame px=%u\n", name, count_obj(root), (unsigned)g_px_drawn);
    g_px_drawn = 0;
}

static void shot(lv_display_t *disp, lv_obj_t *s, const char *name)
{
    lv_screen_load(s);
    lv_obj_invalidate(s);
    for (int i = 0; i < 4; i++) lv_timer_handler();
    lv_refr_now(disp);
    dump_ppm(name, s);
}

static void shot_shell(lv_display_t *disp, const char *name, int off, int page)
{
    shell_offset(off, page);
    lv_screen_load(g_root);
    lv_obj_invalidate(g_root);
    for (int i = 0; i < 4; i++) lv_timer_handler();
    lv_refr_now(disp);
    dump_ppm(name, g_root);
}

static int argv_has(int argc, char **argv, const char *id)
{
    if (argc <= 1) return 1;                 /* 不带参数 = 全渲染 */
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], id)) return 1;
    return 0;
}

int main(int argc, char **argv)
{
    lv_init();

    lv_display_t *disp = lv_display_create(W, H);
    static uint16_t buf[W * 40];
    lv_display_set_flush_cb(disp, flush_cb);
    lv_display_set_buffers(disp, buf, NULL, sizeof(buf), LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* 支持一次传多个页名：./sim.exe wave perf update-avail
     * 之前只认 argv[1]，多传的会被静默忽略，容易把旧图当成"改动没生效"。 */

#define PAGE(id, fn) if (argv_has(argc, argv, id)) shot(disp, fn, id)
    PAGE("ports",  build_ports());
    PAGE("idle",   build_idle());
    PAGE("wave",   build_wave());
    /* 速率模式：点底部小框后的样子。wave-rate 还会把 1# 口的下载值临时改大，
     * 用来验证「超出量程自动升档」（1A→…、1MB/s→10MB/s）。 */
    if (argv_has(argc, argv, "wave-rate")) {
        g_wave_mode = WMODE_RATE;
        shot(disp, build_wave(), "wave-rate");
        g_wave_mode = WMODE_ELEC;
    }
    /* 量程自动升档演示：5# 口 1.48A → 电流档 1A→1.5A→2A */
    if (argv_has(argc, argv, "wave-over")) {
        g_sel_port = 4;
        shot(disp, build_wave(), "wave-over");
        g_sel_port = 0;
    }
    PAGE("perf",   build_perf());
    PAGE("wol",    build_wol());
    PAGE("settings", build_settings());
    PAGE("lang",   build_lang());
    PAGE("wifi",   build_wifi_page());
    PAGE("wifi-scan", build_wifi_scan());
    PAGE("wifi-prov", build_wifi_prov());
    /* 自动定位开启：验证"已定位到 xx"的显示 */
    if (argv_has(argc, argv, "weather-auto")) {
        g_ip_auto = 1;
        shot(disp, build_weather(), "weather-auto");
        g_ip_auto = 0;
    }
    /* 上行未连接：速率相关内容应当全部消失 */
    if (argv_has(argc, argv, "wave-noup")) {
        g_up_online = 0;
        shot(disp, build_wave(), "wave-noup");
        g_up_online = 1;
    }
    /* 长按进度条的静态预览：把关于页的恢复出厂按钮画成按住 60% */
    if (argv_has(argc, argv, "about-hold")) {
        g_hold_preview_pct = 60;
        shot(disp, build_about(), "about-hold");
        g_hold_preview_pct = 0;
    }
    /* 忘记网络的确认态：第一次点「忘记网络」后的样子 */
    if (argv_has(argc, argv, "wifi-forget")) {
        g_forget_arm = 1;
        shot(disp, build_wifi_page(), "wifi-forget");
        g_forget_arm = 0;
    }
    PAGE("weather", build_weather());
    PAGE("city",   build_city());

    /* 按压态对比：把透明热区和实心按钮都置为 PRESSED，看视觉是否柔和 */
    if (argv_has(argc, argv, "press-demo")) {
        lv_obj_t *s = build_weather();   /* 有"自动定位"开关热区和"选择城市"整行 */
        /* 给页面里所有可点对象加 PRESSED，直接看效果 */
        uint32_t n = lv_obj_get_child_count(s);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *c = lv_obj_get_child(s, i);
            if (c && lv_obj_has_flag(c, LV_OBJ_FLAG_CLICKABLE))
                lv_obj_add_state(c, LV_STATE_PRESSED);
        }
        shot(disp, s, "press-demo");
    }

    /* 角度探针：四段四分之一圆，实测 LVGL 的角度→方位映射 */
    if (argv_has(argc, argv, "arc-probe")) {
        static const int pairs[4][2] = { {0,90}, {90,180}, {180,270}, {270,0} };
        for (int i = 0; i < 4; i++) {
            char nm[32];
            snprintf(nm, sizeof(nm), "arc-%d-%d", pairs[i][0], pairs[i][1]);
            shot(disp, build_arc_probe(pairs[i][0], pairs[i][1]), nm);
        }
    }

    /* 长按进度序列：**模拟真实链路**（不手改 g_wake_progress）。
     * 建好页面 → 触发 pressed_cb 起定时器 → 让 LVGL 自己跑 tick，
     * 每 300ms 截一帧。这样测的是"定时器 → g_wake_progress → invalidate
     * → 重绘"整条链路，而不是直接改数字骗自己。 */
    if (argv_has(argc, argv, "wake-hold")) {
        g_wake_state = 1;                       /* 按压态：琥珀色 */
        lv_obj_t *scr = build_wol();

        /* 真实地按下按钮 */
        wake_pressed_cb(NULL);

        char nm[40];
        for (int step = 1; step <= 6; step++) {
            /* 跑够 300ms 的定时器（tick 是 30ms，即 10 拍） */
            for (int k = 0; k < 10; k++) {
                lv_timer_handler();
                lv_tick_inc(30);
            }
            snprintf(nm, sizeof(nm), "wake-hold-%d", step);
            shot(disp, scr, nm);
        }
        if (s_wake_tmr) { lv_timer_delete(s_wake_tmr); s_wake_tmr = NULL; }
        s_wake_ms = 0; g_wake_progress = 0;
    }

    /* 直辖市分类：验证右栏并列 4 个市（北京/上海/天津/重庆） */
    if (argv_has(argc, argv, "city-muni")) {
        g_prov_idx = 0;                  /* 0 = 直辖市分类 */
        shot(disp, build_city(), "city-muni");
        g_prov_idx = REGION_DEFAULT;
    }

    /* 城市页滚动到底：验证省份列表真的能滚（不是只有滚动条画着好看）。
     * 用 lv_obj_scroll_to_y() 直接滚，等价于手指拖到底的效果。 */
    if (argv_has(argc, argv, "city-bottom")) {
        lv_obj_t *s = build_city();
        /* 用 build_city 里记下的句柄，不要按 child 下标猜 ——
         * chrome() 会先创建返回按钮等对象，child 0 根本不是列表容器。 */
        if (s_city_list) {
            lv_obj_scroll_to_y(s_city_list, LV_COORD_MAX, LV_ANIM_OFF);
            printf("[city-bottom] scroll_y=%d max=%d\n",
                   (int)lv_obj_get_scroll_y(s_city_list),
                   (int)lv_obj_get_scroll_bottom(s_city_list));
        }
        shot(disp, s, "city-bottom");
    }
    PAGE("bright", build_bright());
    PAGE("portpower", build_portpower());
    PAGE("about",  build_about());
    /* 演示入口默认隐藏，这个页名专门用来截「解锁后」的样子 */
    if (argv_has(argc, argv, "about-demo")) {
        g_demo_unlocked = 1;
        shot(disp, build_about(), "about-demo");
        g_demo_unlocked = 0;
    }
    PAGE("update-latest", build_update(UPD_LATEST));
    PAGE("update-avail",  build_update(UPD_AVAIL));
    PAGE("update-dl",     build_update(UPD_DOWNLOADING));
    PAGE("update-fail",   build_update(UPD_FAILED));
    PAGE("fault",  build_fault());
#undef PAGE

    /* 图片按钮 + lv_arc 长按进度：0% / 50% / 100% 三帧。
     * V0.13 起待机页已去掉开机按钮，三帧统一取自 P4 远程开机页。 */
    if (argv_has(argc, argv, "wake")) {
        g_wake_state = 0; shot(disp, build_wol(), "wake-0");
        g_wake_state = 1; shot(disp, build_wol(), "wake-50");
        g_wake_state = 2; shot(disp, build_wol(), "wake-done");
        g_wake_state = 0;
    }

    /* 手机桌面式分页：状态栏常驻，只有内容层整页平移 + 吸附 */
    if (argv_has(argc, argv, "swipe")) {
        shell_build();
        shot_shell(disp, "swipe-idle", 0,    0);   /* 停在待机页：状态栏只剩 WiFi */
        shot_shell(disp, "swipe-mid",  280,  1);   /* 待机 → 端口，拖到 50% */
        shot_shell(disp, "swipe-p1",   560,  1);   /* 吸附到端口页 */
        shot_shell(disp, "swipe-p3",   1680, 3);   /* 吸附到主机性能页 */
        g_shell_mode = 0;
    }
    return 0;
}
