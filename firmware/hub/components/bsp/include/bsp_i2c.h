#pragma once
/**
 * @file bsp_i2c.h
 * @brief I2C0 共享总线（INA3221 ×2 + AXS15231E 触摸）
 *
 * H-13 定案（2026-12-02，方案 B）：
 *   ESP32-S3 只有 2 个 I2C 控制器，分配固定为
 *     I2C_NUM_0 @400kHz  → INA3221 #0 0x40 / #1 0x41 + 触摸 0x3B
 *     I2C_NUM_1 @100kHz  → CH637X SMBus 0x16
 *   触摸没有第三条总线，只能与采样共用 I2C0，因此总线的**创建**必须收敛到
 *   一处：谁先建谁负责的写法会让第二个器件拿到 NULL 句柄或重复报错。
 *
 * 用法：
 *   bsp_board_init() 最先调 bsp_i2c0_init()，之后各驱动只调 bsp_i2c0_handle()。
 *   两个接口都不做并发保护——它们只在初始化阶段、单任务里被调用一次。
 */

#include "driver/i2c_master.h"
#include "esp_err.h"

/** 建 I2C0 主总线（幂等）。已在则直接返回 ESP_OK。 */
esp_err_t bsp_i2c0_init(void);

/** 取 I2C0 主总线句柄；未初始化返回 ESP_ERR_INVALID_STATE。 */
esp_err_t bsp_i2c0_handle(i2c_master_bus_handle_t *out);

/** I2C0 上各器件的从地址（7 位） */
#define BSP_I2C0_ADDR_TOUCH     0x3B
#define BSP_I2C0_ADDR_INA3221_0 0x40
#define BSP_I2C0_ADDR_INA3221_1 0x41
