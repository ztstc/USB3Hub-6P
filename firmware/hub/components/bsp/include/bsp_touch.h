#pragma once
/**
 * @file bsp_touch.h
 * @brief AXS15231E 内置触摸（I2C0，0x3B）
 *
 * 与显示共用同一颗芯片：显示走 QSPI，触摸走 I2C。总线按 H-13 方案 B 与
 * INA3221 共用 I2C0（见 bsp_i2c.h），因此本模块只 add device，不建总线。
 *
 * 坐标已按"横屏 560×170"换算过（swap_xy + mirror_x，与 lcd_init_xy 的
 * 硬件横屏方向对齐）。若 EVT 实测方向不符，只需改 bsp_touch.c 里的
 * TOUCH_SWAP_XY / TOUCH_MIRROR_X / TOUCH_MIRROR_Y 三个宏，不要改上层。
 *
 * 本模块不依赖 LVGL：UI 层拿到 bsp_touch_read() 的坐标后自己注册 indev。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct {
    uint16_t x;
    uint16_t y;
    bool     pressed;
} bsp_touch_point_t;

/** 初始化触摸（需先 bsp_i2c0_init()）。未启用 CONFIG_BSP_ENABLE_TOUCH 时返回 ESP_ERR_NOT_SUPPORTED。 */
esp_err_t bsp_touch_init(void);

/** 读一次触点。无触摸时 *p = {0,0,false} 并返回 ESP_OK。 */
esp_err_t bsp_touch_read(bsp_touch_point_t *p);

/** 驱动是否就绪（探测到 0x3B 且初始化成功） */
bool bsp_touch_ready(void);
