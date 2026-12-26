#pragma once
/**
 * @file ui_widgets.h
 * @brief 公共绘图控件与版式常量（从 sim/main.c 移植）
 *
 * 为什么集中在一个头里：
 *   模拟器里这些控件都是 static，因为只有一个 .c。固件要跨文件用
 *   （每个页面一个文件），必须变成有前缀的非 static 符号。
 *   统一 `uiw_` 前缀，避免与 LVGL 的 lv_* 和 BSP 的 bsp_* 混淆。
 *
 * 尺寸/配色**不要在这里改**，源头是 sim/main.c 与 docs/UI规格说明.md。
 * 移植原则：版式与配色原样照搬，只换数据来源。
 */

#include "lvgl.h"
#include "ui_fonts.h"
#include <stdbool.h>
#include <stdint.h>

/* ---------------- 尺寸 ---------------- */
#define UIW_W 560
#define UIW_H 170

/* ---------------- 配色（与 sim/main.c 完全一致） ---------------- */
#define C_BG       0x000000
#define C_CARD     0x17191E
#define C_LINE     0x262A31
#define C_T1       0xECEEF1
#define C_T2       0xA7AEB8
#define C_T3       0x8B929C
#define C_GREEN    0x3ECF8E
#define C_GREEN_D  0x12211A
#define C_GREEN_B  0x2B5C46
#define C_AMBER    0xF2B33D
#define C_AMBER_D  0x211A10
#define C_AMBER_B  0x5C4A22
#define C_RED      0xF0553C
#define C_RED_D    0x241413
#define C_RED_B    0x5F2C26
#define C_IDLE     0x4A5058
#define C_DOT_ON   0xC7D3E3
#define C_DOT_OFF  0x4E5663
#define C_LINK     0x8BBDF0

/* 字体声明来自 ui_fonts.h（上方已 include），不在此重复 extern。 */

/* ---------------- 动作回调（页面的"点了去哪"由 UI 层统一分派） ----------------
 * 各页面只负责画 + 绑定回调，不自己决定跳转目标。
 * 这与模拟器的设计一致（见 sim/main.c 的 do_act 注释）。 */
typedef void (*uiw_act_cb_t)(int arg);

/**
 * @brief 注册全局动作回调。
 *
 * 所有控件的点击最终都调 ui.c 里注册的这个函数。
 * 传 NULL 可清空（测试用）。
 */
void uiw_set_act_cb(uiw_act_cb_t cb);

/** 内部用：派发一次动作 */
void uiw_act(int arg);

/* ---------------- 基础构件 ---------------- */

/** 新建一个页面容器。parent 为 NULL 时创建独立 screen。 */
lv_obj_t *uiw_screen(lv_obj_t *parent);

lv_obj_t *uiw_box(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, int r);
lv_obj_t *uiw_box_bd(lv_obj_t *p, int x, int y, int w, int h, uint32_t bg, uint32_t bd, int r);
lv_obj_t *uiw_text(lv_obj_t *p, const char *s, int x, int y, const lv_font_t *f, uint32_t col);
lv_obj_t *uiw_text_r(lv_obj_t *p, const char *s, int pad, int y, const lv_font_t *f, uint32_t col);
lv_obj_t *uiw_text_c(lv_obj_t *p, const char *s, int x, int y, int w, int h,
                     const lv_font_t *f, uint32_t col);
lv_obj_t *uiw_dot(lv_obj_t *p, int x, int y, int d, uint32_t col);

/** 折线。内部会复制点数组（lv_line 只存指针，这个坑模拟器踩过）。 */
void uiw_polyline(lv_obj_t *p, const lv_point_precise_t *src, int n,
                  int lw, uint32_t col, int rounded);
void uiw_hline(lv_obj_t *p, int x, int y, int w, uint32_t col);
void uiw_vline(lv_obj_t *p, int x, int y, int h, uint32_t col);
void uiw_tri(lv_obj_t *p, int x, int y, uint32_t col);
void uiw_chevron(lv_obj_t *p, int x, int y, uint32_t col);
void uiw_back_arrow(lv_obj_t *p);
void uiw_wifi(lv_obj_t *p, int x, int y, int level, uint32_t on, uint32_t off, int h);
void uiw_wifi_off(lv_obj_t *p, int x, int y, int h);
void uiw_power_glyph(lv_obj_t *p, int cx, int cy, int r, uint32_t col, int lw);
void uiw_switch(lv_obj_t *p, int x, int y, int on, uint32_t accent);

/* ---------------- 可点控件 ---------------- */

/** 统一按压反馈（按下轻微提亮 + 回弹）。透明热区与实心控件会区别处理。 */
void uiw_make_pressable(lv_obj_t *o);

/**
 * @brief 把对象变成可点，点击后派发 `arg`。
 *
 * 透明热区（无实心背景）按下时只叠 20% 白，不整块发白 ——
 * 这是模拟器修过一轮的结果，别退回无条件改 bg_opa。
 */
void uiw_click(lv_obj_t *o, int arg);

/**
 * 胶囊按钮 + 自定义回调（动作号与参数分开传）。
 *
 * 为什么需要这个变体：uiw_click 只接受**一个** int，调用方为了带参数
 * 会写成 `ACT_XXX + n`。而动作枚举是连续编号的，
 * `ACT_UPDATE_ACTION(12) + 1 = 13` 正好等于 `ACT_OPEN_UPDATE`，
 * `+2 = 14` 等于 `ACT_TOGGLE_IPAUTO` —— 参数偏移撞上后面的枚举值，
 * 点"立即更新"会打开更新页、点"重新检查"会去切天气定位。
 * 这类错误在编译期完全看不出来。
 * 需要带参数的动作请用本接口，回调里自己调 ui_do_act(act, n)。
 */
lv_obj_t *uiw_pill_btn_ud(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                          uint32_t bg, uint32_t bd, uint32_t fg,
                          lv_event_cb_t cb, void *ud);

/** 同上，但**按下不做背景高亮**。用于开关这类"点击后自身状态会变"的控件。 */
void uiw_click_quiet(lv_obj_t *o, int arg);

/** 透明热区（内嵌到页面，用于整行可点）。 */
/**
 * 透明点击热区。
 *
 * @param arg  >=0：自动绑定该动作（走 ui_do_act(arg, 0)）
 *             **<0：不绑动作**，只把对象设成可点，由调用方自己
 *                  lv_obj_add_event_cb 挂专用回调（推荐用法）
 *
 * ⚠ 一定要用 -1 而不是 0 表示"不绑"：
 *   0 就是 ACT_PAGE，会在热区上绑一个"跳到第 0 页"的动作，
 *   和调用方自己的回调**同时存在**，先绑的先执行 ——
 *   点「检查更新」会先跳回待机页，看起来像"按钮乱跳/没反应"。
 *   这个坑真实发生过（见 ui_widgets.c 里的注释）。
 */
lv_obj_t *uiw_hit_area(lv_obj_t *p, int x, int y, int w, int h, int arg);

/** 同 uiw_hit_area，但不做按下高亮反馈（用于"点完自己会变样"的控件）。 */
lv_obj_t *uiw_hit_area_quiet(lv_obj_t *p, int x, int y, int w, int h, int arg);

lv_obj_t *uiw_pill_btn(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                       uint32_t bg, uint32_t bd, uint32_t fg, int arg);

/**
 * @brief 长按进度按钮（不可撤销操作专用）。
 *
 * hold_ms=0 表示不需要长按（纯点按）。进度条画在按钮内部左侧。
 * 走满 hold_ms 才派发 arg；提前松手则回零。
 */
lv_obj_t *uiw_hold_btn(lv_obj_t *p, int x, int y, int w, int h,
                       const char *txt, const char *done_txt, int hold_ms,
                       uint32_t bg, uint32_t bd, uint32_t fg, uint32_t bar_col, int arg);

lv_obj_t *uiw_chip(lv_obj_t *p, int x, int y, int w, int h, const char *s,
                   int active, uint32_t accent);

/* ---------------- 子页骨架 ---------------- */

void uiw_row2(lv_obj_t *p, int y, const char *label, const char *val,
              uint32_t vcol, int border, const lv_font_t *vf);
void uiw_row2l(lv_obj_t *p, int y, const char *label, const char *val,
               uint32_t vcol, int border, const lv_font_t *vf);

/** 子页头部：← + 标题 + 右侧状态 + 分隔线 */
void uiw_chrome(lv_obj_t *p, const char *title, const char *right, uint32_t rc);

/**
 * @brief 顶部状态栏（常驻，不随页面滑动）。
 *
 * @param badge_state 0 绿(已连) 1 琥珀(离线/降速) 2 灰(未配网)
 * @param wlevel      WiFi 格数 0..4
 */
lv_obj_t *uiw_status_bar(lv_obj_t *p, const char *time, const char *date,
                         const char *link, int badge_state, const char *pwr,
                         int alert, int wlevel, int ovc);

/** 状态栏 WiFi 图标左侧的黄橙色过流保护胶囊（三角形感叹号 + 文字）。 */
void uiw_ovc_badge(lv_obj_t *p);

/** 页码点（当前页高亮） */
void uiw_page_dots(lv_obj_t *p, int cur, int n);
