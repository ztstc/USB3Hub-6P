#pragma once
/**
 * @file bsp_display.h
 * @brief AXS15231E 560x170 横屏（QSPI）+ 背光
 *
 * 关键点（V1.3 已核实）：横屏靠厂商 lcd_init_xy 初始化表实现"硬件旋转"，
 * 不要把 LVGL 逻辑分辨率设成 170x560 再软件转 90°，那样白白多一次整屏转置。
 *
 * 依赖托管组件：espressif/esp_lcd_axs15231b (2.1.*)
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define BSP_LCD_H_RES   560
#define BSP_LCD_V_RES   170

typedef struct {
    void *panel;    /* esp_lcd_panel_handle_t */
    void *io;       /* esp_lcd_panel_io_handle_t */
} bsp_lcd_t;

/**
 * 显示是否已成功初始化。
 *
 * 用于上层（ui 组件）判断"要不要起 LVGL"：CONFIG_BSP_ENABLE_DISPLAY=n 时
 * bsp_display_init() 不会被编译进来，此函数返回 false，UI 层据此跳过，
 * 不要用一个恒返回 ESP_OK 的假实现骗上层。
 */
bool bsp_display_ready(void);

esp_err_t bsp_display_init(bsp_lcd_t *out);
esp_err_t bsp_display_backlight(bool on);
esp_err_t bsp_display_set_brightness(uint8_t percent);   /* 0~100 */

/** 直接刷一块区域（RGB565，行优先，长度 = w*h*2） */
esp_err_t bsp_display_draw_bitmap(int x1, int y1, int x2, int y2, const void *data);
uint32_t bsp_display_last_te_us(void);
uint32_t bsp_display_last_wait_us(void);
uint32_t bsp_display_last_copy_us(void);
uint32_t bsp_display_last_send_us(void);

/** 等 TE 上升沿后再刷，抑制横屏滚动撕裂（超时返回 ESP_ERR_TIMEOUT 则直接刷） */
esp_err_t bsp_display_wait_te(uint32_t timeout_ms);
