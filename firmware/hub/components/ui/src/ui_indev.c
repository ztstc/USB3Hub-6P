/**
 * @file ui_indev.c
 * @brief 触摸 → LVGL 指针输入设备
 *
 * bsp_touch_read() 一次给出"有没有按、按在哪"，正好是 LVGL 9 的
 * LV_INDEV_STATE_PRESSED/RELEASED + 点坐标模型，不需要自己做手势状态机。
 *
 * 注意：读失败时**不要**报 PRESSED。曾有过把读取错误当成"按着不放"的写法，
 * 结果是触摸线松了以后界面被一个幽灵手指按住，所有控件都点不了也滑不动。
 */

#include "ui_indev.h"
#include "ui_core.h"
#include "ui_perf.h"

#include "bsp_touch.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "ui_indev";
static bool s_ready;

/* 最近一次采样的缓存，供翻页拖拽读取（见 ui_indev_last_point 的说明）。
 * 只在 touch_read_cb 里写，其它地方只读，所以不需要加锁。 */
static uint16_t s_last_x, s_last_y;
static bool     s_last_pressed;
static bool     s_last_valid;

/* ── 模拟触点（调试用）───────────────────────────────────────
 * 打开后 touch_read_cb 直接返回这里设定的坐标，不再读 I2C。
 * 用途：不接屏幕也能从串口注入"按下/拖动/松开"，自己验证
 * 翻页吸附、按钮点击这些交互，不必反复让人手点。
 * 见 hostlink 的 {"t":"dbg","cmd":"touch",...}。 */
static bool     s_sim_on;
static uint16_t s_sim_x, s_sim_y;
static bool     s_sim_pressed;

/* 每次新的按下沿递增：poll_drag 用它区分“上一次的松手还没轮询到”的
 * 快速连续点击，避免把两次独立点按的坐标差算成一次拖动。 */
static bool     s_prev_press;
static uint32_t s_press_seq;
static bool     s_real_down;      /* 真实触摸已稳定按下 */
static uint8_t  s_real_up_miss;   /* 连续读为松开/读失败的次数，防单帧瞬断 */

static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;

    /* 调试模式：用注入的坐标代替真实触摸 */
    if (s_sim_on) {
        s_real_down = false;
        s_real_up_miss = 0;
        if (s_sim_pressed && !s_prev_press) s_press_seq++;
        s_prev_press = s_sim_pressed;
        s_last_x = s_sim_x;
        s_last_y = s_sim_y;
        s_last_pressed = s_sim_pressed;
        s_last_valid = true;
        data->point.x = s_sim_x;
        data->point.y = s_sim_y;
        data->state = s_sim_pressed ? LV_INDEV_STATE_PRESSED
                                    : LV_INDEV_STATE_RELEASED;
        return;
    }

    bsp_touch_point_t p = { 0, 0, false };

    uint32_t perf_t0 = (uint32_t)esp_timer_get_time();
    esp_err_t touch_err = bsp_touch_read(&p);
    ui_perf_touch((uint32_t)esp_timer_get_time() - perf_t0);
    bool raw_pressed = (touch_err == ESP_OK) && p.pressed;
    if (raw_pressed) {
        s_real_down = true;
        s_real_up_miss = 0;
    } else if (s_real_down && s_real_up_miss < 2) {
        /* 滑动中途偶发单帧0点/INT瞬时抖动/I2C读失败：先保持这次按下，
         * 连续3帧(~18ms)都没有触点才真正松开。否则一次毛刺就会产生
         * RELEASED→新PRESSED沿，poll_drag 按新序列重置起点，表现就是
         * “有概率划不动/划到一半断掉”。 */
        s_real_up_miss++;
        raw_pressed = true;
        p.x = s_last_x;
        p.y = s_last_y;
    } else {
        s_real_down = false;
        s_real_up_miss = 0;
    }
    if (touch_err != ESP_OK && !raw_pressed) {
        /* 真读失败且不在按住防抖中：当作没按（见文件头） */
        data->state   = LV_INDEV_STATE_RELEASED;
        data->point.x = 0;
        data->point.y = 0;
        return;
    }
    p.pressed = raw_pressed;

    /* 触摸坐标诊断：每次"按下沿"打一条，用来确认**触摸坐标系与显示坐标系是否一致**。
     * 方向宏配错时的典型表现就是"按钮画在这里，点那里才响应"。
     * 点屏幕左上角应接近 (0,0)，右下角应接近 (559,169)。 */
    {
        if (raw_pressed && !s_prev_press) {
            s_press_seq++;
            ESP_LOGI(TAG, "TOUCH raw(%d,%d) -> lvgl(%d,%d)  [屏 %dx%d]",
                     (int)p.x, (int)p.y, (int)p.x, (int)p.y,
                     UI_H_RES, UI_V_RES);
        }
        s_prev_press = raw_pressed;
    }

    /* 只在按下且本次读到有效触点时更新坐标。bsp_touch_read 在松手帧返回
     * x=0,y=0；若松手时也把它写进缓存，poll_drag 的松手分支会拿到x=0，
     * 速度采样末点变成0 → vx巨大负值 → 不管左滑右滑都被惯性判定成“下一页”。
     * 松手保留最后按下的坐标（LVGL点击判定也需要这个点）。 */
    if (raw_pressed && touch_err == ESP_OK) {
        s_last_x = p.x;
        s_last_y = p.y;
    }
    s_last_pressed = raw_pressed;
    s_last_valid = true;

    if (raw_pressed) {
        data->state   = LV_INDEV_STATE_PRESSED;
        data->point.x = p.x;
        data->point.y = p.y;
    } else {
        /* 松手时保留最后一次坐标：LVGL 用它判定"在哪个控件上松开"，
         * 归零会让本应落在控件上的松手被当成滑到了屏幕左上角。 */
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

esp_err_t ui_indev_register(void)
{
    if (s_ready) return ESP_OK;
    if (!bsp_touch_ready()) return ESP_ERR_NOT_SUPPORTED;

    lv_indev_t *indev = lv_indev_create();
    if (!indev) return ESP_ERR_NO_MEM;

    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(indev, touch_read_cb);
    /* LVGL 默认 16ms 轮询输入（约62Hz），快速滑动每帧只有1个点，容易丢
     * 松手沿、连续点击粘连。输入读定时器保持6ms（约167Hz）；实测0.9.30
     * 把周期从8→6ms，在已验证可滑动的原LVGL输入路径上提升跟手度。 */
    lv_timer_t *read_timer = lv_indev_get_read_timer(indev);
    if (read_timer) lv_timer_set_period(read_timer, 6);
    /* 读到屏幕范围外的坐标时 LVGL 会 clamp，这里不用自己裁 */

    s_ready = true;
    ESP_LOGI(TAG, "触摸已接入 LVGL（%dx%d）", UI_H_RES, UI_V_RES);
    return ESP_OK;
}

bool ui_indev_ready(void)
{
    return s_ready;
}

void ui_indev_sim_set(int x, int y, int pressed, int enable)
{
    if (enable < 0) {
        s_sim_on = false;      /* 关闭模拟，恢复真实触摸 */
        return;
    }
    s_sim_on = true;
    s_sim_pressed = pressed ? true : false;
    if (x >= 0) s_sim_x = (uint16_t)x;
    if (y >= 0) s_sim_y = (uint16_t)y;
}

bool ui_indev_last_point(uint16_t *x, uint16_t *y, bool *pressed)
{
    if (!s_last_valid) return false;
    if (x) *x = s_last_x;
    if (y) *y = s_last_y;
    if (pressed) *pressed = s_last_pressed;
    return true;
}

uint32_t ui_indev_press_seq(void)
{
    return s_press_seq;
}
