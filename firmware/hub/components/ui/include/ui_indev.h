#pragma once
/**
 * @file ui_indev.h
 * @brief 触摸接入 LVGL（bsp_touch_read → lv_indev）
 *
 * 为什么要单独一层：bsp_touch 明确写了"本模块不依赖 LVGL：UI 层拿到坐标后
 * 自己注册 indev"。这里就是那个"UI 层"。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/** 注册 LVGL 指针输入设备。需先 lv_init() 与 bsp_touch_init()。 */
esp_err_t ui_indev_register(void);

/** 触摸是否可用（bsp_touch_ready() 为真且注册成功） */
bool ui_indev_ready(void);

/**
 * 取最近一次 LVGL 读到的触点（不访问 I2C，读的是缓存）。
 *
 * 为什么需要它：翻页拖拽不能用 LVGL 的 LV_EVENT_PRESSING ——
 * 那个事件的 event param 是"被按的对象"而不是 indev，取不到可靠位移
 * （模拟器 sim/win/main_win.c 也是因此改成主循环轮询的）。
 * 但也不能在主循环里再 bsp_touch_read() 一次：I2C 上重复读会与
 * LVGL 的 indev 抢总线、坐标不同步。
 * 折中：indev 读的时候顺手存一份，拖拽逻辑读这份缓存。
 *
 * @param x       输出 x 坐标（可为 NULL）
 * @param y       输出 y 坐标（可为 NULL）
 * @param pressed 输出是否按下（可为 NULL）
 * @return true 表示已有有效采样（至少读过一次）
 */
bool ui_indev_last_point(uint16_t *x, uint16_t *y, bool *pressed);

/** 每次新的按下沿递增（用于区分快速连续点击与同一次拖动）。 */
uint32_t ui_indev_press_seq(void);

/**
 * 注入模拟触点（调试用）。
 * @param x,y   坐标，传 -1 表示保持上次值
 * @param pressed 1=按下 0=松开
 * @param enable  1=启用模拟（不再读 I2C）, -1=关闭模拟
 */
void ui_indev_sim_set(int x, int y, int pressed, int enable);
