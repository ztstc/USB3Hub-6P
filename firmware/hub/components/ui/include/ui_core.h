#pragma once
/**
 * @file ui_core.h
 * @brief LVGL 接入层：显示驱动 + tick + 主任务
 *
 * 职责边界（很重要）：
 *   - 本组件只负责"把 LVGL 跑起来"：初始化、flush 回调、tick、注册 indev、跑主循环
 *   - 页面内容由 ui_pages（后续）提供，本组件不画任何界面
 *
 * 这样做的理由：sim/ 里的页面代码要能原样搬过来复用，接入层就必须足够薄。
 *
 * 线程约定（硬规则，违反必崩）：
 *   所有 lv_* 调用必须在同一个任务里（LVGL 不是线程安全的）。
 *   因此 ui_loop_task 独占 LVGL，其他任务只能通过 ui_post() 投递动作。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/** 屏幕尺寸（与 BSP 一致；sim 也用同一组值） */
#define UI_H_RES 560
#define UI_V_RES 170

/**
 * 初始化 LVGL 并启动 UI 任务。
 *
 * 前置条件：bsp_board_init() 已完成（显示与触摸都已就绪）。
 * 若显示未启用（CONFIG_BSP_ENABLE_DISPLAY=n），返回 ESP_ERR_NOT_SUPPORTED，
 * 调用方应把它当"无屏版本"继续跑，不要 ESP_ERROR_CHECK 崩机。
 */
esp_err_t ui_start(void);

/**
 * 取当前绘图缓冲（调试用）。
 *
 * DIRECT 模式下这块内存任意时刻都保存完整一屏，可直接导出还原画面：
 *   const uint16_t *fb; int w, h;
 *   ui_debug_get_fb(&fb, &w, &h);
 *   // fb[y*w+x] 是 RGB565（LVGL 原生小端）
 *
 * @return false 表示显示尚未初始化
 */
bool ui_debug_get_fb(const uint16_t **buf, int *w, int *h);

/** 把当前画面以 SHOTB/SHOTE 标记打到 console（调试用）。step=2 约 95KB 文本。 */
void ui_debug_dump_shot(int step);

/**
 * @brief 异步截图：投递到 UI 任务里执行，保证读到"刚渲染完"的整屏。
 *
 * 为什么不能从别的任务直接读：LVGL 不是线程安全的，渲染途中读 buffer
 * 会拿到半帧；而且 lv_refr_now() 也必须和渲染在同一个任务里。
 */
esp_err_t ui_debug_shot_async(int step);

/**
 * @brief 异步经 HID 下发截图，供没有 UART/COM 口时做真机视觉验证。
 *
 * 输出 NDJSON：{"t":"shot_hid","ev":"begin","w":..,"h":..}、
 * 若干 {"t":"shot_hid","ev":"data","row":..,"x":..,"n":..,"hex":"...."}、
 * {"t":"shot_hid","ev":"end"}。每像素 4 hex 字符（RGB565，与 UART 截图相同）。
 */
esp_err_t ui_debug_shot_hid_async(int step);

/** 异步注入一次点击（按下 ms 毫秒后松开）。 */
esp_err_t ui_debug_tap(int x, int y, int ms);

/** 异步长按（用于验证长按进度条/恢复出厂这类交互，别在脚本里误触发）。 */
esp_err_t ui_debug_hold(int x, int y, int ms);

/** 异步按文字找可点控件并点击其中心（自动化测试用）。 */
esp_err_t ui_debug_tap_text(const char *text);

/** 异步注入一次滑动（从 x1,y1 到 x2,y2，历时 ms）。 */
esp_err_t ui_debug_swipe(int x1, int y1, int x2, int y2, int ms);

/** 异步打印当前屏所有可点控件的矩形与文字（行为回归基线）。 */
esp_err_t ui_debug_dump_hits(void);

/** 异步打印当前页面状态（page / 是否有子页）。 */
esp_err_t ui_debug_dump_state(void);

/** 调试：强制息屏（off=1）/点亮（off=0）。 */
void ui_debug_screen_force(int off);

/**
 * @brief 性能探针：逐页重建 + 强制整屏重绘，打印页面对象数和 render 估算。
 *
 * 会短暂切页并重建页面，结束后回到原页。只给调试通道用。
 */
esp_err_t ui_debug_render_probe(void);

/**
 * 截图导出中（console 被大块文本占用）。
 *
 * 主循环等周期性 printf 应检查此标志并让路，否则日志会插进
 * SHOTB..SHOTE 中间，PC 端解析出的图会缺行。
 */
bool ui_debug_busy(void);

/** LVGL 是否已经跑起来（调试用） */
bool ui_is_running(void);

/** OTA 升级状态遮罩（在 LVGL UI 任务里调用，读 hostlink_state）。 */
void ui_ota_status_tick(void);


/**
 * 从其他任务投递一个动作到 UI 任务里执行。
 *
 * LVGL 非线程安全，任何非 UI 任务都**不得直接调用 lv_***；
 * 要改界面只能走这里。不阻塞：UI 忙时立即返回 ESP_ERR_TIMEOUT，由调用方决定是否重试。
 */
esp_err_t ui_post(void (*fn)(void *arg), void *arg);

/**
 * 打印 LVGL 内存分布（PSRAM 命中次数 / 内部回退次数 / 两区空闲量）。
 *
 * 由 ui_lv_mem.c 的 LVGL 自定义分配器提供。用途：上板首启时确认
 * ① 帧缓冲确实落在内部 RAM ② PSRAM 仍有充足余量 ③ 没有发生内部回退。
 * 若 "内部 RAM 空闲" 低于 40 KB，说明该把更多东西挪到 PSRAM。
 */
void ui_lv_mem_dump(void);

/**
 * 真实 CPU 空闲率 0~100（LVGL perf 角标的数据源）。
 *
 * 语义：**自上次调用以来**的区间空闲率，不是开机至今平均。
 * 实现见 ui_cpu_stat.c（FreeRTOS 运行时间统计 + 双核容量修正）。
 *
 * 名字故意和 LVGL 期望的 idle 钩子一致 —— 项目 CMakeLists 用
 * LV_SYSMON_GET_IDLE=ui_cpu_get_idle_percent 把 lv_sysmon 指到这里。
 */
uint32_t ui_cpu_get_idle_percent(void);

/** 打一行 CPU 统计（诊断用） */
void ui_cpu_dump(void);
