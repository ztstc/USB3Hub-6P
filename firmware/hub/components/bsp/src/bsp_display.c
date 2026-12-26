/**
 * @file bsp_display.c
 * @brief AXS15231E 560x170 横屏（demo 用 SPI / 自绘 HUB 用 QSPI）+ 背光
 *
 * 说明：这份文件在恢复 180° 翻转时被误覆盖后重写，保留原来的行为：
 *   · DIRECT 整帧发送，按 40 行分段，段缓冲在内部 RAM，发前做 RGB565 字节交换
 *   · 异步 DMA 完成回调 + 计数信号量，分段间复用两块 ping-pong 缓冲
 *   · demo 板走单线 SPI（40MHz），HUB 板走 QSPI（40MHz，32 位命令）
 *   · 背光 LEDC PWM，20kHz/10bit，初始 0
 *
 * 180° 先不在这里做，恢复基础显示后再单独加发送端倒序。
 */

#include "sdkconfig.h"

#if CONFIG_BSP_ENABLE_DISPLAY

#include "bsp_display.h"
#include "bsp_pins.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_axs15231b.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

#include "../lcd_init_xy.inc"

static const char *TAG = "bsp_lcd";

#define LCD_HOST        SPI2_HOST
#define LCD_PCLK_HZ     (40 * 1000 * 1000)
#define LCD_BAND_ROWS   40
#define LCD_BAND_MAX    ((BSP_LCD_V_RES + LCD_BAND_ROWS - 1) / LCD_BAND_ROWS)
#define LCD_SWAP_BYTES  1
#define LCD_ROTATE_180  1

/* 两块板现在都走 QSPI（demo 也用了 QSPI 引脚，DC 不接）。
 * 之前 bsp_pins.h 里“demo 用 SPI”的注释是旧方案，实际 build 是 QSPI。 */
#define LCD_USE_QSPI    1
#define LCD_IO_DC       (-1)

#define BL_LEDC_CH      LEDC_CHANNEL_0
#define BL_LEDC_TIMER   LEDC_TIMER_0

static esp_lcd_panel_handle_t s_panel;
static esp_lcd_panel_io_handle_t s_io;
static SemaphoreHandle_t s_trans_done;
static SemaphoreHandle_t s_te_sem;
static bool s_te_ready;
static bool s_te_sync_enabled = true;
static uint16_t *s_band_buf[2];
static uint8_t s_bright = 100;
static uint32_t s_last_te_us;
static uint32_t s_last_wait_us;
static uint32_t s_last_copy_us;
static uint32_t s_last_send_us;

static void IRAM_ATTR lcd_te_isr(void *arg)
{
    (void)arg;
    BaseType_t hp = pdFALSE;
    if (s_te_sem) xSemaphoreGiveFromISR(s_te_sem, &hp);
    if (hp == pdTRUE) portYIELD_FROM_ISR();
}

static bool IRAM_ATTR lcd_color_trans_done_cb(esp_lcd_panel_io_handle_t io,
                                               esp_lcd_panel_io_event_data_t *edata,
                                               void *user_ctx)
{
    (void)io; (void)edata; (void)user_ctx;
    BaseType_t hp = pdFALSE;
    if (s_trans_done) xSemaphoreGiveFromISR(s_trans_done, &hp);
    return hp == pdTRUE;
}

static void backlight_init(void)
{
    ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = BL_LEDC_TIMER,
        .freq_hz = 20000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&tcfg));
    ledc_channel_config_t ccfg = {
        .gpio_num = BSP_LCD_BL,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = BL_LEDC_CH,
        .timer_sel = BL_LEDC_TIMER,
        .duty = 0,
        .hpoint = 0,
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ccfg));
}

esp_err_t bsp_display_init(bsp_lcd_t *out)
{
    backlight_init();

    s_trans_done = xSemaphoreCreateCounting(LCD_BAND_MAX, 0);
    if (!s_trans_done) return ESP_ERR_NO_MEM;

    size_t band_px = (size_t)BSP_LCD_H_RES * LCD_BAND_ROWS;
    for (int i = 0; i < 2; i++) {
        s_band_buf[i] = heap_caps_malloc(band_px * sizeof(uint16_t),
                                         MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (!s_band_buf[i]) {
            ESP_LOGW(TAG, "band buffer %d alloc failed", i);
        }
    }

#if LCD_USE_QSPI
    spi_bus_config_t buscfg = {
        .data0_io_num = BSP_LCD_D0,
        .data1_io_num = BSP_LCD_D1,
        .data2_io_num = BSP_LCD_D2,
        .data3_io_num = BSP_LCD_D3,
        .sclk_io_num = BSP_LCD_SCLK,
        .max_transfer_sz = band_px * 2,
    };
#else
    spi_bus_config_t buscfg = {
        .mosi_io_num = BSP_LCD_D0,
        .miso_io_num = -1,
        .sclk_io_num = BSP_LCD_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = band_px * 2,
    };
#endif
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &buscfg, SPI_DMA_CH_AUTO),
                        TAG, "spi bus");

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = BSP_LCD_CS,
        .dc_gpio_num = LCD_IO_DC,
        .spi_mode = LCD_USE_QSPI ? 3 : 0,
        .pclk_hz = LCD_PCLK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = LCD_USE_QSPI ? 32 : 8,
        .lcd_param_bits = 8,
        .flags.quad_mode = LCD_USE_QSPI,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                                 &io_cfg, &io), TAG, "panel io");

    esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = lcd_color_trans_done_cb,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_register_event_callbacks(io, &cbs, NULL),
                        TAG, "io callbacks");

    axs15231b_vendor_config_t vendor = {
        .init_cmds = lcd_init_cmds_xy,
        .init_cmds_size = sizeof(lcd_init_cmds_xy) / sizeof(axs15231b_lcd_init_cmd_t),
        .flags = { .use_qspi_interface = LCD_USE_QSPI },
    };
    esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = BSP_LCD_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config = &vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_axs15231b(io, &pcfg, &s_panel), TAG, "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "init");

    /* COLMOD=0x55; QSPI 需要 32 位命令封装，SPI 用普通 8 位命令 */
    if (LCD_USE_QSPI) {
        uint32_t cmd = ((uint32_t)0x3A << 8) | ((uint32_t)0x02 << 24);
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, cmd, (uint8_t[]){0x55}, 1),
                            TAG, "colmod qspi");
    } else {
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, 0x3A, (uint8_t[]){0x55}, 1),
                            TAG, "colmod spi");
    }

    /* TE 输入：面板 V-blank 上升沿触发 GPIO 中断，UI 刷帧前等这个边沿。 */
    s_te_sem = xSemaphoreCreateBinary();
    gpio_config_t te = {
        .pin_bit_mask = 1ULL << BSP_LCD_TE,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_POSEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&te));
    esp_err_t isr_err = gpio_install_isr_service(0);
    if (isr_err == ESP_OK || isr_err == ESP_ERR_INVALID_STATE) {
        if (gpio_isr_handler_add(BSP_LCD_TE, lcd_te_isr, NULL) == ESP_OK) {
            s_te_ready = true;
            ESP_LOGI(TAG, "TE 上升沿同步已启用（GPIO%d）", BSP_LCD_TE);
        }
    }

    /* 填一帧黑；完整帧，避免 DIRECT 首帧残留随机 GRAM */
    s_io = io;
    size_t full_px = (size_t)BSP_LCD_H_RES * BSP_LCD_V_RES;
    uint16_t *black = heap_caps_malloc(full_px * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
    if (black) {
        memset(black, 0, full_px * sizeof(uint16_t));
        bsp_display_draw_bitmap(0, 0, BSP_LCD_H_RES, BSP_LCD_V_RES, black);
        heap_caps_free(black);
    } else {
        ESP_LOGW(TAG, "black frame alloc failed");
    }

    /* 组件 v2.1.1 的 disp_on_off 参数是反的：false = 开显示。 */
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, false), TAG, "disp on");
    if (out) { out->panel = s_panel; out->io = io; }
    ESP_LOGI(TAG, "AXS15231E %dx%d %s %dMHz ready",
             BSP_LCD_H_RES, BSP_LCD_V_RES, LCD_USE_QSPI ? "QSPI" : "SPI",
             LCD_PCLK_HZ / 1000000);
    return ESP_OK;
}

bool bsp_display_ready(void) { return s_panel != NULL; }

static const void *lcd_prepare_band(const uint8_t *src, int W, int H, int band_idx,
                                    uint16_t *dst, uint64_t *copy_us)
{
    int y = band_idx * LCD_BAND_ROWS;
    int rows = H - y;
    if (rows > LCD_BAND_ROWS) rows = LCD_BAND_ROWS;
    const size_t row_bytes = (size_t)W * 2;
#if LCD_ROTATE_180
    /* 输出第 band 段取源图最底下一段；段内行和像素都倒序。 */
    int src_y1 = H - band_idx * LCD_BAND_ROWS;
    int src_y0 = src_y1 - rows;
    if (src_y0 < 0) src_y0 = 0;
    if (src_y1 > H) src_y1 = H;
    const uint16_t *seg = (const uint16_t *)(src + (size_t)src_y0 * row_bytes);
    int seg_rows = src_y1 - src_y0;
    const void *send_ptr = seg;
#if LCD_SWAP_BYTES
    if (dst) {
        int64_t c0 = esp_timer_get_time();
        for (int r = 0; r < seg_rows; r++) {
            /* 按源行正向读取PSRAM（cache/预取更友好），写入目的行时倒序；
             * 目的行 r = seg_rows-1-src_r；行内 32位 chunk 反向写回并 bswap。 */
            const uint32_t *sp = (const uint32_t *)(seg + (size_t)r * W);
            uint32_t *dp = (uint32_t *)(dst + (size_t)(seg_rows - 1 - r) * W);
            int pairs = W / 2;
            int k = 0;
            /* 64位一次处理4个RGB565像素（两对32位字64位字节序反转）；
             * W=560时每行首地址4字节/8字节对齐，pairs=280为偶数。 */
            for (; k + 1 < pairs; k += 2) {
                uint64_t v = *(const uint64_t *)&sp[k];
                *(uint64_t *)&dp[pairs - 2 - k] = __builtin_bswap64(v);
            }
            for (; k < pairs; k++) dp[pairs - 1 - k] = __builtin_bswap32(sp[k]);
            if (W & 1) {
                uint16_t v = seg[(size_t)r * W];
                dst[(size_t)(seg_rows - 1 - r) * W + W - 1] =
                    (uint16_t)((v << 8) | (v >> 8));
            }
        }
        *copy_us += (uint64_t)(esp_timer_get_time() - c0);
        send_ptr = dst;
    }
#endif
    return send_ptr;
#else
    const uint8_t *seg = src + (size_t)y * row_bytes;
    const void *send_ptr = seg;
#if LCD_SWAP_BYTES
    if (dst) {
        int64_t c0 = esp_timer_get_time();
        const uint16_t *sb = (const uint16_t *)seg;
        for (int r = 0; r < rows; r++) {
            const uint16_t *srow = sb + (size_t)r * W;
            uint16_t *drow = dst + (size_t)r * W;
            const uint32_t *sp = (const uint32_t *)srow;
            uint32_t *dp = (uint32_t *)drow;
            int pairs = W / 2;
            for (int k = 0; k < pairs; k++) dp[k] = __builtin_bswap32(sp[k]);
            if (W & 1) {
                uint16_t v = srow[W - 1];
                drow[W - 1] = (uint16_t)((v << 8) | (v >> 8));
            }
        }
        *copy_us += (uint64_t)(esp_timer_get_time() - c0);
        send_ptr = dst;
    }
#endif
    return send_ptr;
#endif
}

esp_err_t bsp_display_draw_bitmap(int x1, int y1, int x2, int y2, const void *data)
{
    (void)x1; (void)y1; (void)x2; (void)y2;
    if (!s_panel || !data) return ESP_ERR_INVALID_STATE;
    const uint8_t *src = (const uint8_t *)data;
    const int W = BSP_LCD_H_RES;
    const int H = BSP_LCD_V_RES;
    uint64_t wait_us = 0, copy_us = 0, send_us = 0;
    const int band_count = (H + LCD_BAND_ROWS - 1) / LCD_BAND_ROWS;

    /* 先在内部RAM里准备前两段：这段时间可与等待 TE 的 V-blank 重叠。
     * 原来是“等TE→再逐段bswap/发送”，每次白等~7ms再花~5ms做CPU搬运。 */
    const void *pre_ptr[2] = { NULL, NULL };
    for (int b = 0; b < band_count && b < 2; b++) {
        if (s_band_buf[b]) pre_ptr[b] = lcd_prepare_band(src, W, H, b, s_band_buf[b], &copy_us);
    }

    /* TE 上升沿到来后再开始发第0段。如果准备期间刚好来了 TE，直接使用这个
     * 新鲜边沿，不再丢掉后多等一整帧。 */
    int64_t te_t0 = esp_timer_get_time();
    if (s_te_sync_enabled) {
        bool fresh = pre_ptr[0] && (xSemaphoreTake(s_te_sem, 0) == pdTRUE);
        if (!fresh) {
            esp_err_t te_err = bsp_display_wait_te(25);
            if (te_err != ESP_OK) {
                s_te_sync_enabled = false;
                ESP_LOGW(TAG, "TE 无信号（%s），关闭 TE 同步", esp_err_to_name(te_err));
            }
        }
    }
    s_last_te_us = (uint32_t)(esp_timer_get_time() - te_t0);
    xSemaphoreTake(s_trans_done, 0);
    int bands = 0;
    int cur = 0;

    for (int y = 0; y < H; y += LCD_BAND_ROWS) {
        int rows = H - y;
        if (rows > LCD_BAND_ROWS) rows = LCD_BAND_ROWS;
        int ye = y + rows;
        const void *send_ptr;
        if (bands < 2) {
            if (pre_ptr[bands]) send_ptr = pre_ptr[bands];
            else send_ptr = lcd_prepare_band(src, W, H, bands, s_band_buf[cur], &copy_us);
        } else {
            int64_t w0 = esp_timer_get_time();
            BaseType_t got = xSemaphoreTake(s_trans_done, pdMS_TO_TICKS(50));
            wait_us += (uint64_t)(esp_timer_get_time() - w0);
            if (got != pdTRUE) return ESP_ERR_TIMEOUT;
            send_ptr = lcd_prepare_band(src, W, H, bands, s_band_buf[cur], &copy_us);
        }
        int64_t sd0 = esp_timer_get_time();
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, y, W, ye, send_ptr);
        send_us += (uint64_t)(esp_timer_get_time() - sd0);
        if (err != ESP_OK) return err;
        bands++;
        cur ^= 1;
    }

    int tail = bands >= 2 ? 2 : bands;
    for (int i = 0; i < tail; i++) {
        int64_t w0 = esp_timer_get_time();
        BaseType_t got = xSemaphoreTake(s_trans_done, pdMS_TO_TICKS(50));
        wait_us += (uint64_t)(esp_timer_get_time() - w0);
        if (got != pdTRUE) return ESP_ERR_TIMEOUT;
    }
    s_last_wait_us = (uint32_t)wait_us;
    s_last_copy_us = (uint32_t)copy_us;
    s_last_send_us = (uint32_t)send_us;
    return ESP_OK;
}

uint32_t bsp_display_last_te_us(void) { return s_last_te_us; }
uint32_t bsp_display_last_wait_us(void) { return s_last_wait_us; }
uint32_t bsp_display_last_copy_us(void) { return s_last_copy_us; }
uint32_t bsp_display_last_send_us(void) { return s_last_send_us; }

esp_err_t bsp_display_wait_te(uint32_t timeout_ms)
{
    if (!s_panel) return ESP_ERR_INVALID_STATE;
    if (!s_te_ready || !s_te_sem) return ESP_ERR_NOT_SUPPORTED;
    /* 丢掉上一次可能残留的信号，只等下一个上升沿 */
    xSemaphoreTake(s_te_sem, 0);
    if (xSemaphoreTake(s_te_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) return ESP_OK;
    return ESP_ERR_TIMEOUT;
}

esp_err_t bsp_display_set_brightness(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_bright = percent;
    uint32_t duty = ((uint32_t)percent * 1023) / 100;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH, duty);
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH);
}

esp_err_t bsp_display_backlight(bool on)
{
    if (on) return bsp_display_set_brightness(s_bright ? s_bright : 100);
    ledc_set_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH, 0);
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, BL_LEDC_CH);
}

uint8_t bsp_display_get_brightness(void) { return s_bright; }

void bsp_display_del(void)
{
    if (s_panel) { esp_lcd_panel_del(s_panel); s_panel = NULL; }
    if (s_io) { esp_lcd_panel_io_del(s_io); s_io = NULL; }
    for (int i = 0; i < 2; i++) {
        if (s_band_buf[i]) { heap_caps_free(s_band_buf[i]); s_band_buf[i] = NULL; }
    }
    if (s_trans_done) { vSemaphoreDelete(s_trans_done); s_trans_done = NULL; }
}

#else
esp_err_t bsp_display_init(bsp_lcd_t *out) { (void)out; return ESP_ERR_NOT_SUPPORTED; }
void bsp_display_del(void) { }
esp_err_t bsp_display_draw_bitmap(int a, int b, int c, int d, const void *e)
{ (void)a; (void)b; (void)c; (void)d; (void)e; return ESP_ERR_NOT_SUPPORTED; }
uint32_t bsp_display_last_te_us(void) { return 0; }
uint32_t bsp_display_last_wait_us(void) { return 0; }
uint32_t bsp_display_last_copy_us(void) { return 0; }
uint32_t bsp_display_last_send_us(void) { return 0; }
esp_err_t bsp_display_wait_te(uint32_t t) { (void)t; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t bsp_display_set_brightness(uint8_t p) { (void)p; return ESP_ERR_NOT_SUPPORTED; }
esp_err_t bsp_display_backlight(bool on) { (void)on; return ESP_ERR_NOT_SUPPORTED; }
uint8_t bsp_display_get_brightness(void) { return 0; }
bool bsp_display_ready(void) { return false; }
#endif
