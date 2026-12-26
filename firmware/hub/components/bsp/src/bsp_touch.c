/**
 * @file bsp_touch.c
 * @brief AXS15231E 内置触摸驱动封装（esp_lcd_touch_axs15231b）
 *
 * 为什么用托管组件而不是自己写寄存器序列：
 *   AXS15231 的触摸是"自定义 I2C 协议"（固定长度读、坐标在报文固定偏移、
 *   按下判定看第一个字节的 bit），厂商没有公开寄存器手册，只有 espressif
 *   维护的 esp_lcd_touch_axs15231b 里那份实现是经过验证的。自己照示例
 *   抄一遍只会多一份需要同步维护的代码。
 *
 * 开启步骤（默认关闭，保证没联网时也能编过）：
 *   1) components/bsp/idf_component.yml 里取消 esp_lcd_axs15231b 的注释
 *   2) idf.py reconfigure（拉取组件）
 *   3) menuconfig → BSP config → Enable AXS15231E touch
 *
 * 硬件：SDA/SCL = GPIO17/18，与 INA3221 共 I2C0；INT = GPIO15（可不用，
 * 这里走轮询）；RST = GPIO16（与屏同域，必须在屏初始化之后拉）。
 */

#include "bsp_touch.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "bsp_pins.h"

#include "esp_log.h"
#include "esp_check.h"
#include "driver/gpio.h"

#if CONFIG_BSP_ENABLE_TOUCH
/* esp_lcd_axs15231b 这个托管组件同时提供**显示驱动**和**触摸驱动**：
 * 触摸的构造函数 esp_lcd_touch_new_i2c_axs15231b() 就声明在
 * esp_lcd_axs15231b.h 里，**没有独立的 esp_lcd_touch_axs15231b.h**
 * （这里曾经按"两个组件"来写，导致 __has_include 恒假、编译期报错）。 */
#if !__has_include("esp_lcd_axs15231b.h")
#error "CONFIG_BSP_ENABLE_TOUCH=y 但没拉取 espressif/esp_lcd_axs15231b：请先启用 components/bsp/idf_component.yml 里的依赖并 idf.py reconfigure"
#endif

#include "esp_lcd_axs15231b.h"
#include "esp_lcd_touch.h"      /* esp_lcd_touch_read_data / get_data / config 类型 */
#include "driver/gpio.h"

static const char *TAG = "bsp_touch";

/* 方向：面板物理坐标是 170(宽)×560(高) 竖屏，显示侧用 lcd_init_xy 做了
 * 硬件横屏，触摸只能软件换算成同一方向。
 * 与厂商 esp32s3-idf5-axs15231b-spi-lvgl9 示例一致（swap_xy + mirror_x）。
 * EVT 若发现左右/上下反了，只改这三个宏，四个组合总有一个对。 */
/* 触摸方向 —— 两套板不同，必须分开。
 *
 * 自绘 HUB 板：AXS15231E 的触摸 IC 原始坐标是 560x170（面板竖放），
 *   而我们把屏做成横屏（硬件 lcd_init_xy），所以需要 swap_xy + mirror_x
 *   把坐标转过来。这套值与厂商 esp32s3-idf5-axs15231b-spi-lvgl9 示例一致。
 *
 * OSPTEK demo 板：它的 board_config.h 里 ORIENT=ROTATE90，于是
 *     SWAP_XY  = (ORIENT == PORTRAIT)  = 0
 *     MIRROR_X = (ORIENT == ROTATE270) = 0
 *     MIRROR_Y = (ORIENT != ROTATE90)  = 0
 *   三个全 0 —— 因为那块板是靠**面板自身**的横屏模式，不是软件转。
 *
 * ⚠ 方向错了的表现：画面正常但触摸错位/镜像（点左边响右边）。
 *   这是上板首先要在意的事，比颜色对不对重要得多。 */
#if BSP_BOARD == BSP_BOARD_OSPTEK
#define TOUCH_SWAP_XY   0
#define TOUCH_MIRROR_X  1   /* 显示整体翻 180°：X/Y 都取反 */
#define TOUCH_MIRROR_Y  1
#else
/* HUB 板和 demo 是同一块 560x170 横屏、同样做 180° 发帧翻转；
 * 触摸也按 demo 的坐标变换：不交换 X/Y，X/Y 都镜像。
 * 之前 HUB 分支写成 swap=1、mirror 0/1，实际把 X/Y 转成了 90°，
 * 表现就是“横向滑不动、只能移动一点点”。 */
#define TOUCH_SWAP_XY   0
#define TOUCH_MIRROR_X  1
#define TOUCH_MIRROR_Y  1
#endif

static esp_lcd_touch_handle_t s_tp;
static bool     s_touch_down;
static uint16_t s_last_x, s_last_y;

esp_err_t bsp_touch_init(void)
{
    if (s_tp) return ESP_OK;

    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(bsp_i2c0_handle(&bus), TAG, "I2C0 未初始化");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_AXS15231B_CONFIG();
    io_cfg.scl_speed_hz = 400 * 1000;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &io_cfg, &io), TAG, "panel io");

    const esp_lcd_touch_config_t cfg = {
        .x_max = BSP_LCD_H_RES,     /* 560：swap 后 X 是面板长边 */
        .y_max = BSP_LCD_V_RES,     /* 170 */
        .rst_gpio_num = BSP_TOUCH_RST,
        .int_gpio_num = BSP_TOUCH_INT,
        .levels = { .reset = 0, .interrupt = 0 },
        .flags  = {
            .swap_xy  = TOUCH_SWAP_XY,
            .mirror_x = TOUCH_MIRROR_X,
            .mirror_y = TOUCH_MIRROR_Y,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_axs15231b(io, &cfg, &s_tp), TAG, "touch new");
    /* INT 低有效；加内部上拉，避免某些批次悬空读成高电平。 */
    gpio_set_pull_mode(BSP_TOUCH_INT, GPIO_PULLUP_ONLY);

    ESP_LOGI(TAG, "AXS15231 触摸就绪 @0x%02X（I2C0 共用，%dx%d，swap=%d mirror=%d/%d）",
             BSP_I2C0_ADDR_TOUCH, BSP_LCD_H_RES, BSP_LCD_V_RES,
             TOUCH_SWAP_XY, TOUCH_MIRROR_X, TOUCH_MIRROR_Y);
    return ESP_OK;
}

esp_err_t bsp_touch_read(bsp_touch_point_t *p)
{
    if (!p) return ESP_ERR_INVALID_ARG;
    p->x = 0; p->y = 0; p->pressed = false;
    if (!s_tp) return ESP_ERR_INVALID_STATE;

    esp_err_t err = esp_lcd_touch_read_data(s_tp);
    if (err != ESP_OK) return err;

    esp_lcd_touch_point_data_t pt;
    uint8_t cnt = 0;
    err = esp_lcd_touch_get_data(s_tp, &pt, &cnt, 1);
    if (err != ESP_OK) return err;

    if (cnt > 0) {
        p->x = pt.x;
        p->y = pt.y;
        p->pressed = true;
        s_touch_down = true;
        s_last_x = pt.x;
        s_last_y = pt.y;
        return ESP_OK;
    }

    /* AXS15231B 在手指按住不动时，偶发返回 0 个点，但 INT 仍为低。
     * 如果这里直接报 RELEASED，poll_drag 就会把“按住”当成松手并翻页。
     * 只有本次按下已经有效读到过坐标 (s_touch_down) 才沿用；刚松手后再按
     * 时若第一帧返回0点，绝不能沿用上一次松手时的旧坐标，否则会把两个
     * 相隔很远的手势拼成一次拖动，表现为“快速点同一处/连续点击时页面瞬移”。 */
    if (s_touch_down && gpio_get_level(BSP_TOUCH_INT) == 0) {
        p->x = s_last_x;
        p->y = s_last_y;
        p->pressed = true;
        return ESP_OK;
    }
    s_touch_down = false;
    return ESP_OK;
}

bool bsp_touch_ready(void)
{
    return s_tp != NULL;
}

#else  /* !CONFIG_BSP_ENABLE_TOUCH */

esp_err_t bsp_touch_init(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t bsp_touch_read(bsp_touch_point_t *p)
{
    if (p) { p->x = 0; p->y = 0; p->pressed = false; }
    return ESP_ERR_NOT_SUPPORTED;
}
bool bsp_touch_ready(void) { return false; }

#endif
