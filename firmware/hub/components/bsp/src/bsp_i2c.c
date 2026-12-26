/**
 * @file bsp_i2c.c
 * @brief I2C0 主总线：INA3221 ×2 与 AXS15231E 触摸共用（H-13 方案 B）
 *
 * 为什么把建总线收敛到这里：
 *   IDF 5.x 的新 I2C 驱动里，一个 i2c_port 只能对应一个 i2c_master_bus_handle_t。
 *   之前这条总线的创建写在 bsp_monitor.c 内部，触摸再接进来时就只能：
 *     ① 重复调 i2c_new_master_bus() → 第二次直接报 ESP_ERR_INVALID_STATE；
 *     ② 或者反过来让触摸先建、采样后建 → 依赖初始化顺序，改一处就炸。
 *   收敛成"板级先建一次、各器件只取句柄"后，两个驱动互不知道对方存在。
 *
 * 上拉：板上 4.7kΩ → 3V3_A。这里保留 enable_internal_pullup = true 只是
 * 兜底（内部上拉约 45kΩ，400kHz 下几乎不起作用），不能替代外部上拉。
 */

#include "bsp_i2c.h"
#include "bsp_pins.h"

#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "bsp_i2c";

static i2c_master_bus_handle_t s_bus;

esp_err_t bsp_i2c0_init(void)
{
    if (s_bus) return ESP_OK;

    /* 两套板的 I2C0 含义不同，必须分开：
     *
     * 自绘 HUB 板：一条总线挂 3 个器件（INA3221 0x40 / 0x41 + 触摸 0x3B），
     *   引脚是 BSP_SENS_SDA/SCL（GPIO17/18）。
     *
     * OSPTEK demo 板：只有触摸（0x3B），引脚是 BSP_TOUCH_SDA/SCL（GPIO40/41）。
     *   板上**没有** INA3221，BSP_SENS_SDA/SCL 是 -1；若仍按 -1 建总线，
     *   i2c_new_master_bus 会直接返回 INVALID_ARG，整个触摸初始化失败。
     *   所以这里按板型取引脚，而不是无条件用 SENS 那一对。 */
#if BSP_BOARD == BSP_BOARD_OSPTEK
    const int sda = BSP_TOUCH_SDA;
    const int scl = BSP_TOUCH_SCL;
    const char *what = "触摸 0x3B（demo 板独立总线）";
#else
    const int sda = BSP_SENS_SDA;
    const int scl = BSP_SENS_SCL;
    const char *what = "INA3221 0x40/0x41 + 触摸 0x3B";
#endif

    const i2c_master_bus_config_t cfg = {
        .i2c_port    = I2C_NUM_0,
        .sda_io_num  = sda,
        .scl_io_num  = scl,
        .clk_source  = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&cfg, &s_bus), TAG, "I2C0 创建失败");

    ESP_LOGI(TAG, "I2C0 就绪 SDA=%d SCL=%d（%s）", sda, scl, what);
    return ESP_OK;
}

esp_err_t bsp_i2c0_handle(i2c_master_bus_handle_t *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    if (!s_bus) return ESP_ERR_INVALID_STATE;
    *out = s_bus;
    return ESP_OK;
}
