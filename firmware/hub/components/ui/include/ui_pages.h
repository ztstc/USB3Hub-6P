#pragma once
/**
 * @file ui_pages.h
 * @brief 所有页面 builder 的声明与注册表
 *
 * 页面 builder 的约定（与 sim/main.c 一致）：
 *   · 返回**已建好内容的容器**，尺寸 560×170
 *   · 页面自己画状态栏以外的所有内容；状态栏由 shell 统一管理
 *   · 可点控件调 uiw_click(o, arg)，不自己决定跳转目标
 *   · 不持有跨页状态（状态放 ui_state.c，页面只读）
 */

#include "lvgl.h"
#include "ui_shell.h"
#include <stdbool.h>

/* ---------------- 6 个主页面 ----------------
 *
 * ⚠ **主页面必须接收 parent，不能用 uiw_screen(NULL)**。
 *
 * 这是踩过的坑：大量 6 个页面各自调用 uiw_screen(NULL)，
 * 每个都创建了独立的 screen，而不是 g_pages 的子对象 ——
 * 结果它们全是孤立的屏，永远不会被显示。
 * 现象是"背光亮着但屏幕全黑"，而启动日志里
 * "界面已建立：对象 20 个" 才是真正的线索（正常应有 200+）。
 *
 * 主页面必须画进 shell 提供的横向容器里，才能靠改容器偏移滑动。 */
lv_obj_t *ui_page_build_idle(lv_obj_t *parent);       /* 待机：时钟 / 天气 / 城市 */

/** 刷新待机页大时钟（由 ui_shell_refresh_header 定时调用）。
 *  页面不存在时直接返回，可安全调用。 */
void ui_page_idle_tick(void);
lv_obj_t *ui_page_build_ports(lv_obj_t *parent);      /* 端口总览：6 格 */
void ui_page_ports_tick(void);                        /* 端口总览：5Hz 原地刷新读数/速率 */
lv_obj_t *ui_page_build_wave(lv_obj_t *parent);       /* 波形：双模式 + 历史曲线 */
void ui_page_wave_tick(void);                         /* 波形页：5Hz 读数据/读数 */
void ui_page_wave_frame_tick(void);                   /* 波形页：30fps chart 位置插值 */
lv_obj_t *ui_page_build_perf(lv_obj_t *parent);       /* 主机性能：4 个指标 */
void ui_page_perf_tick(void);                         /* 主机性能：收到新 metrics 后刷新 */
void ui_page_portstate_tick(void);                    /* 端口状态子页：5Hz 原地刷新 */
lv_obj_t *ui_page_build_wol(lv_obj_t *parent);        /* 远程开机：长按 + 进度环 */
void ui_page_wol_tick(void);                          /* WOL 目标变更后刷新页面 */
bool ui_page_wol_holding(void);                       /* 长按进行中：shell 暂停翻页手势 */
lv_obj_t *ui_page_build_settings(lv_obj_t *parent);   /* 设置：6 张卡片 */
lv_obj_t *ui_page_build_deepseek(lv_obj_t *parent);   /* DeepSeek API 余额（可选页） */
void ui_page_deepseek_tick(void);
lv_obj_t *ui_page_build_calendar(lv_obj_t *parent);   /* 可选页：月历 */
void ui_page_calendar_tick(void);
lv_obj_t *ui_page_build_whale(lv_obj_t *parent);      /* 可选页：DeepSeek 大肥鱼余额 */
void ui_page_whale_tick(void);
lv_obj_t *ui_page_build_music(lv_obj_t *parent);      /* 可选页：电脑音乐 / 歌词 / 频谱 */
void ui_page_music_tick(void);
lv_obj_t *ui_page_build_spectrum(lv_obj_t *parent);   /* 可选页：电脑音乐频谱 + 大按钮 */
void ui_page_spectrum_tick(void);

/** 主页面构建函数类型（要 parent），与子页的 ui_page_builder_t（无参）区分 */
typedef lv_obj_t *(*ui_page_root_fn_t)(lv_obj_t *parent);

/* ---------------- 子页 ---------------- */
lv_obj_t *ui_page_build_lang(void);
lv_obj_t *ui_page_build_wifi(void);
lv_obj_t *ui_page_build_wifi_scan(void);
lv_obj_t *ui_page_build_wifi_prov(void);
lv_obj_t *ui_page_build_weather(void);
lv_obj_t *ui_page_build_city(void);
lv_obj_t *ui_page_build_bright(void);
lv_obj_t *ui_page_build_portstate(void);
lv_obj_t *ui_page_build_about(void);
lv_obj_t *ui_page_build_update(void);
lv_obj_t *ui_page_build_fault(void);

/** 城市页：保存/读取左侧省份列表的滚动位置（子页重建时保持不跳顶）。 */
void    ui_city_save_scroll(void);
int32_t ui_city_scroll_y(void);

/**
 * @brief 按索引取主页面 builder。
 *
 * 返回 NULL 表示该页未实现 —— shell 会跳过它并打 WARN，
 * 而不是崩机（这样"实现一半"也能上板看效果）。
 */
ui_page_root_fn_t ui_pages_builder(ui_page_t page);
