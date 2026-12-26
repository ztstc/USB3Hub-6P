/**
 * @file lcd_colortest.c
 * @brief 屏幕自检：纯色填屏 + 条纹 + 渐变，一次性定位偏色/滚动问题
 *
 * 用法：在 app_main 里 UI 启动之前调 lcd_colortest_run()，
 *       或 menuconfig 打开 CONFIG_LCD_COLOR_TEST 后自动跑一次。
 *
 * 为什么需要这个：
 *   "偏色 + 滚动线" 有多种可能，光靠猜会走很多弯路：
 *     ① 像素格式错（RGB565 vs BGR565、byte swap）→ 纯色块颜色不对
 *     ② QRAM 寻址错（窗口坐标/极性）→ 色块位置错、出现斜纹
 *     ③ 时序错（PCLK 太快/太慢）→ 色块边缘抖动、撕裂
 *     ④ GRAM 写入没等完成 → 滚动、残影
 *   纯色填屏是最便宜的判据：如果"纯红"显示成纯红，格式就是对的，
 *   问题在寻址或时序；如果显示成蓝色，就是 R/B 反了，一目了然。
 *
 * 测试序列（每项 1.5 秒，共 9 秒）：
 *   红 → 绿 → 蓝 → 白 → 黑 → 横条纹 → 竖条纹 → 渐变
 */

#include "bsp_display.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdint.h>

static const char *TAG = "colortest";

/* RGB565 常用色 */
#define C_RED    0xF800
#define C_GREEN  0x07E0
#define C_BLUE   0x001F
#define C_WHITE  0xFFFF
#define C_BLACK  0x0000
#define C_YELLOW 0xFFE0
#define C_CYAN   0x07FF
#define C_MAGENTA 0xF81F

/**
 * 用给定颜色填满整屏。
 *
 * @param rows_per_chunk 每次写多少行。分块是为了少占内存：
 *        560×20×2 = 22KB，内部 RAM 够用。
 *
 * 为什么用 bsp_display_draw_bitmap（同步版）而不是 esp_lcd_panel_draw_bitmap：
 *   同步版会等 DMA 真正完成才返回。自检就是要看"逐块写完后的最终结果"，
 *   异步的话下一块可能覆盖上一块还在传的数据，滚动现象会被放大。
 */
static void fill_screen(uint16_t color, int rows_per_chunk)
{
    if (rows_per_chunk < 1) rows_per_chunk = 1;

    size_t px = (size_t)BSP_LCD_H_RES * rows_per_chunk;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) {
        ESP_LOGE(TAG, "填色缓冲申请失败");
        return;
    }
    for (size_t i = 0; i < px; i++) buf[i] = color;

    for (int y = 0; y < BSP_LCD_V_RES; y += rows_per_chunk) {
        int rows = BSP_LCD_V_RES - y;
        if (rows > rows_per_chunk) rows = rows_per_chunk;
        bsp_display_draw_bitmap(0, y, BSP_LCD_H_RES, y + rows, buf);
    }

    heap_caps_free(buf);
}

/** 横条纹：每 N 行一换色 */
static void fill_stripes_h(void)
{
    const int BAND = 10;
    size_t px = (size_t)BSP_LCD_H_RES * BAND;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) return;

    for (int y = 0; y < BSP_LCD_V_RES; y += BAND) {
        /* 交替红/绿/蓝/白，能立刻看出行序是否错乱 */
        uint16_t c = ((y / BAND) % 2) ? C_RED : C_GREEN;
        if ((y / BAND) % 4 >= 2) c = C_BLUE;
        for (size_t i = 0; i < px; i++) buf[i] = c;

        int rows = BSP_LCD_V_RES - y;
        if (rows > BAND) rows = BAND;
        /* 复用同一块 buffer，但只写前 rows*W 个像素 —— 颜色已填满 */
        bsp_display_draw_bitmap(0, y, BSP_LCD_H_RES, y + rows, buf);
    }
    heap_caps_free(buf);
}

/** 竖条纹：每 N 列一换色（用于判断列寻址/字节序） */
static void fill_stripes_v(void)
{
    const int BAND = 20;
    size_t px = (size_t)BSP_LCD_H_RES * 10;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) return;

    for (size_t i = 0; i < px; i++) {
        int x = (int)(i % BSP_LCD_H_RES);
        int band = x / BAND;
        uint16_t c;
        switch (band % 3) {
        case 0: c = C_RED;   break;
        case 1: c = C_GREEN; break;
        default: c = C_BLUE; break;
        }
        buf[i] = c;
    }
    for (int y = 0; y < BSP_LCD_V_RES; y += 10) {
        int rows = BSP_LCD_V_RES - y;
        if (rows > 10) rows = 10;
        bsp_display_draw_bitmap(0, y, BSP_LCD_H_RES, y + rows, buf);
    }
    heap_caps_free(buf);
}

/** 水平渐变（黑→红），用来判断是否有台阶/带宽问题 */
static void fill_gradient(void)
{
    size_t px = (size_t)BSP_LCD_H_RES * 10;
    uint16_t *buf = heap_caps_malloc(px * sizeof(uint16_t),
                                     MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!buf) return;

    for (size_t i = 0; i < px; i++) {
        int x = (int)(i % BSP_LCD_H_RES);
        /* 5 位红色通道从 0 到 31 */
        uint16_t r = (uint16_t)((x * 32 / BSP_LCD_H_RES) & 0x1F);
        buf[i] = (uint16_t)(r << 11);
    }
    for (int y = 0; y < BSP_LCD_V_RES; y += 10) {
        int rows = BSP_LCD_V_RES - y;
        if (rows > 10) rows = 10;
        bsp_display_draw_bitmap(0, y, BSP_LCD_H_RES, y + rows, buf);
    }
    heap_caps_free(buf);
}

void lcd_colortest_run(void)
{
    if (!bsp_display_ready()) {
        ESP_LOGW(TAG, "显示未就绪，跳过自检");
        return;
    }

    struct { const char *name; uint16_t color; } solids[] = {
        { "红", C_RED }, { "绿", C_GREEN }, { "蓝", C_BLUE },
        { "白", C_WHITE }, { "黑", C_BLACK },
    };

    ESP_LOGI(TAG, "=== 屏幕自检开始（约 9 秒）===");
    ESP_LOGI(TAG, "看屏：每次应显示**纯色整屏**，颜色与日志一致");

    for (size_t i = 0; i < sizeof(solids) / sizeof(solids[0]); i++) {
        ESP_LOGI(TAG, "→ 应为【%s】", solids[i].name);
        fill_screen(solids[i].color, 20);
        vTaskDelay(pdMS_TO_TICKS(1500));
    }

    ESP_LOGI(TAG, "→ 应为【横向彩条】(红/绿/蓝交替，每 10 行一换)");
    fill_stripes_h();
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, "→ 应为【纵向彩条】(红/绿/蓝交替，每 20 列一换)");
    fill_stripes_v();
    vTaskDelay(pdMS_TO_TICKS(1500));

    ESP_LOGI(TAG, "→ 应为【黑→红水平渐变】(左黑右红，无台阶)");
    fill_gradient();
    vTaskDelay(pdMS_TO_TICKS(1500));

    fill_screen(C_BLACK, 20);
    ESP_LOGI(TAG, "=== 自检结束。判读方法 ===");
    ESP_LOGI(TAG, "  红色显示成蓝色 → R/B 反了（rgb_ele_order 或 byte swap）");
    ESP_LOGI(TAG, "  色块位置错/斜纹 → 窗口寻址错（CASET/RASET 或 MADCTL）");
    ESP_LOGI(TAG, "  纯色正常但条纹错乱 → 单行对齐/步长错");
    ESP_LOGI(TAG, "  渐变有台阶 → 位深不匹配");
}
