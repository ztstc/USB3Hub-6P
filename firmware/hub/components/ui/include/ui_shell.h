#pragma once
/**
 * @file ui_shell.h
 * @brief 6 页左右翻页容器 + 常驻状态栏 + 子页导航
 *
 * 结构（与模拟器一致）：
 *
 *   g_root (独立 screen, 560x170)
 *    ├── g_header     常驻状态栏层（不跟着滑动；待机页时精简成只留 WiFi）
 *    ├── g_pages      6 页横向排列的大容器，宽 6*560，靠 x 偏移滑动
 *    │    ├── page0 待机    ├── page1 端口    ├── page2 波形
 *    │    ├── page3 性能    ├── page4 开机    └── page5 设置
 *    └── g_dots       页码点层
 *
 * 子页是独立的 screen（不是 g_root 的孩子），打开时 load 进来、返回时回 g_root。
 */

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

/** 主页面数量 */
#define UI_SHELL_PAGES 11

/**
 * 给「需要保留滚动」的容器打这个标记。
 *
 * 背景：ui_shell 会在进入子页时递归关掉整棵对象树的滚动（防止整页被
 * 意外拖走）。但有些容器**本身就该滚**（例：选择省份的长列表），
 * 被一并关掉就会出现"滚不动"。
 *
 * 用法：在创建该容器后 `lv_obj_add_flag(list, UI_FLAG_KEEP_SCROLL);`
 * 借 LVGL 现成的 USER_1 位，不需要额外维护白名单。
 */
#define UI_FLAG_KEEP_SCROLL   LV_OBJ_FLAG_USER_1

/** 页面索引 */
typedef enum {
    UI_PG_IDLE = 0,
    UI_PG_PORTS,
    UI_PG_WAVE,
    UI_PG_PERF,
    UI_PG_WOL,
    UI_PG_SETTINGS,
    UI_PG_DEEPSEEK,
    UI_PG_CALENDAR,
    UI_PG_WHALE,
    UI_PG_MUSIC,
    UI_PG_SPECTRUM,
} ui_page_t;

/**
 * @brief 建立整个界面（6 页 + 状态栏 + 页码点）。
 *
 * 必须在 ui_start() 里、LVGL 初始化之后调用一次。
 * 内部会调用各页面的 builder，所以耗时可观（真机首次约几十 ms）。
 */
void ui_shell_build(void);

/** 跳到指定主页面（带动画）。越界会被 clamp。 */
void ui_shell_go_page(ui_page_t page);

/** 性能探针加载过临时 screen 后，恢复 shell 根 screen。 */
void ui_shell_reload_root(void);

/** 性能探针：重建并显示指定主页面，返回该页对象。只给调试通道用。 */
void ui_shell_probe_show(int page);
lv_obj_t *ui_shell_probe_obj(int page);

/** 当前主页面索引 */
int ui_shell_cur_page(void);
bool ui_shell_snap_ready(void);
/* 息屏被触摸唤醒时，吞掉这一次触摸，避免“唤醒顺便点进按钮”。 */
void ui_shell_ignore_next_touch(void);
int ui_shell_snap_ok_count(void);

/** 重建某一页（原地重建，不带动画）。用于数据变化后刷新内容。 */
void ui_shell_rebuild_page(ui_page_t page);

/**
 * @brief 打开一个子页。
 *
 * @param builder  子页构建函数
 * @param parent   返回目标；NULL 表示返回主页面。
 *                 例：从「关于」进「检查更新」时 parent=build_about，
 *                 返回会回到关于，而不是一路弹回主页面。
 */
struct ui_sub_page;
typedef lv_obj_t *(*ui_page_builder_t)(void);
void ui_shell_open_sub(ui_page_builder_t builder, ui_page_builder_t parent);

/** 打开子页，返回时回主页面 */
void ui_shell_open_sub_top(ui_page_builder_t builder);

/** 返回（有 parent 先回 parent，否则回主页面） */
void ui_shell_back(void);

/** 原地重建当前子页（不淡入）。用于改开关/选城市等"不离开本页"的更新。 */
void ui_shell_rebuild_sub(void);

/** 是否有子页打开 */
bool ui_shell_in_sub(void);

/** 当前子页是否由 builder b 创建（用于"状态变了只刷新相关子页"）。 */
bool ui_shell_sub_is(ui_page_builder_t b);

/** 强制刷新状态栏（时间/连线/功率变了的时候调用） */
void ui_shell_refresh_header(void);

/**
 * 翻页拖拽轮询 —— **必须每帧调用**（UI 主循环里）。
 *
 * 为什么是轮询而不是 LVGL 事件：LV_EVENT_PRESSING 的 event param 是
 * "被按的对象"不是 indev，取不到可靠位移；实测表现为"能拖动但松手不吸附"。
 * 详见 ui_shell.c 里该函数的注释。
 */
void ui_shell_poll_drag(void);
void ui_shell_visibility_tick(void);

/**
 * 取走"拖动翻页后应被忽略的那一次点击"标志。
 *
 * @return true  表示这次点击是滑动松手的误触，调用方应直接丢弃
 *
 * 必须在动作派发入口（ui_do_act）调用一次：滑动到某页松手时，
 * 落点往往压在卡片上，LVGL 照样派发 CLICKED，不拦就会"滑页变跳页"。
 */
bool ui_shell_suppress_click_consume(void);
