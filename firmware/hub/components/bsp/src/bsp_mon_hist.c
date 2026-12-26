/**
 * @file bsp_mon_hist.c
 * @brief 采样历史环形缓冲实现
 *
 * 设计要点：
 *   ① 数据放 PSRAM（5.76 KB，内部 RAM 紧张，这种"大块低频访问"适合外挂）
 *   ② 一把轻量互斥锁保护环形指针与数据；
 *      采集任务在 core 0、UI 在 core 1，两边必然并发
 *   ③ 读取端拿到的是**已展开的时间序列**，不需要自己处理回绕
 */

#include "bsp_mon_hist.h"
#include "bsp_monitor.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "hist";

/* 一次性分配一块连续内存，6 路 × 120 点 × 2 个 float。
 * 分开申请容易碎片化，连续一块更稳。 */
typedef struct {
    float amp[BSP_HIST_POINTS];
    float volt[BSP_HIST_POINTS];
    /* 速率历史：与电流/电压同一条环形（共用 s_head / s_count），
     * 所以三条曲线的时间轴天然对齐，可以直接叠在一起看。
     * 单位 KB/s（见头文件说明）。 */
    float rx_kbs[BSP_HIST_POINTS];
    float tx_kbs[BSP_HIST_POINTS];
} hist_ch_t;

static hist_ch_t *s_ch;          /* PSRAM：6 个 hist_ch_t */
static uint16_t   s_head;        /* 下一个写入下标（所有通道共用同一个环形位置） */
static uint16_t   s_count;       /* 已填充点数，封顶 BSP_HIST_POINTS */
static volatile uint32_t s_gen;  /* 每推一帧 +1，UI 用来判断是否有新点 */
static bool       s_ch_valid[BSP_MON_CH_NUM];
static SemaphoreHandle_t s_lock;

/* 上一次 push 是否真的写入了（供 push_rates 判断能否回填）。
 * 若 INA 某帧读失败、没走 push，head 不会前进，此时速率不能再写 head-1
 * （那会覆盖上一帧的电数据）。 */
static bool       s_pushed_this_tick;

void bsp_hist_init(void)
{
    if (s_lock) return;                 /* 已初始化 */

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        ESP_LOGE(TAG, "互斥锁创建失败，波形历史不可用");
        return;
    }

    /* PSRAM 优先；失败退回内部 RAM（5.76KB 内部 RAM 也放得下，
     * 只是会更挤 —— 波形功能不该因为内存分区而整个不可用） */
    s_ch = heap_caps_malloc(sizeof(hist_ch_t) * BSP_MON_CH_NUM,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_ch) {
        s_ch = heap_caps_malloc(sizeof(hist_ch_t) * BSP_MON_CH_NUM,
                                MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (s_ch) ESP_LOGW(TAG, "PSRAM 不足，历史缓冲退回内部 RAM（会挤压其它模块）");
    }
    if (!s_ch) {
        ESP_LOGE(TAG, "历史缓冲申请失败（需 %u B）",
                 (unsigned)(sizeof(hist_ch_t) * BSP_MON_CH_NUM));
        return;
    }

    memset(s_ch, 0, sizeof(hist_ch_t) * BSP_MON_CH_NUM);
    s_head = 0;
    s_count = 0;
    memset(s_ch_valid, 0, sizeof(s_ch_valid));

    ESP_LOGI(TAG, "波形历史就绪：%d 路 × %d 点（%d 秒 @5Hz），占用 %u B"
             "（电流/电压/上下传速率四组曲线共用一条环形）",
             BSP_MON_CH_NUM, BSP_HIST_POINTS, BSP_HIST_POINTS / 5,
             (unsigned)(sizeof(hist_ch_t) * BSP_MON_CH_NUM));
}

void bsp_hist_push(const float *amp_ma, const float *volt_mv, int n, bool *valid)
{
    if (!s_ch || !s_lock) return;
    if (n > BSP_MON_CH_NUM) n = BSP_MON_CH_NUM;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) != pdTRUE) {
        /* 拿不到锁就丢这一帧：波形历史丢一帧完全无所谓，
         * 而阻塞采集任务会连带拖慢整个 5Hz 节拍，得不偿失。 */
        return;
    }

    s_pushed_this_tick = false;      /* 本帧开始，先假定没写上 */

    uint16_t idx = s_head;
    for (int i = 0; i < n; i++) {
        /* 无效帧写 NAN 而不是 0：
         * 波形页遇到 NAN 会断线（画成断开），而 0 会被画成"掉到零"的假尖峰。
         * 这是"传感器读不到 ≠ 电流为零"这条硬规则在图形上的延续。 */
        if (valid && valid[i]) {
            s_ch[i].amp[idx]  = amp_ma[i];
            s_ch[i].volt[idx] = volt_mv[i];
            s_ch_valid[i] = true;
        } else {
            s_ch[i].amp[idx]  = __builtin_nanf("");
            s_ch[i].volt[idx] = __builtin_nanf("");
        }
    }

    s_head = (uint16_t)((idx + 1) % BSP_HIST_POINTS);
    if (s_count < BSP_HIST_POINTS) s_count++;
    s_pushed_this_tick = true;
    s_gen++;

    xSemaphoreGive(s_lock);
}

void bsp_hist_push_rates(const uint32_t *rx_bps, const uint32_t *tx_bps, int n)
{
    if (!s_ch || !s_lock) return;
    if (n > BSP_MON_CH_NUM) n = BSP_MON_CH_NUM;

    /* 本帧没有电数据可回填（INA 读失败）时，速率也无处依附 —— 丢弃这一帧。
     * 丢掉比画错位置好：画错位置会让曲线出现"同一时刻两个值"的伪尖峰。 */
    if (!s_pushed_this_tick) return;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(10)) != pdTRUE) return;

    /* 关键：写的是**上一帧**的位置（head - 1），而不是 head。
     *
     * 为什么：bsp_hist_push() 写完电压电流后已经把 head 前进了 1，
     * 速率是同一次 5Hz 慢通道里紧接着推的。若这里再写 head 并前进，
     * 会造成一帧占两个槽位，三条曲线的点对不上时间轴。
     * 所以速率要回填到刚写的那一格 —— 用 (head + POINTS - 1) % POINTS。
     */
    uint16_t idx = (uint16_t)((s_head + BSP_HIST_POINTS - 1) % BSP_HIST_POINTS);

    for (int i = 0; i < n; i++) {
        /* B/s → KB/s。未连接传 0，那是"真的没数据流"，与 NAN 不同。 */
        s_ch[i].rx_kbs[idx] = (float)rx_bps[i] / 1024.0f;
        s_ch[i].tx_kbs[idx] = (float)tx_bps[i] / 1024.0f;
    }

    xSemaphoreGive(s_lock);
}

uint16_t bsp_hist_copy_rates(int ch, float *rx_kbs_out, float *tx_kbs_out)
{
    if (!s_ch || !s_lock || !rx_kbs_out || !tx_kbs_out) return 0;
    if (ch < 0 || ch >= BSP_MON_CH_NUM) return 0;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) != pdTRUE) return 0;

    uint16_t cnt = s_count;
    if (cnt > BSP_HIST_POINTS) cnt = BSP_HIST_POINTS;

    for (uint16_t i = 0; i < cnt; i++) {
        uint16_t p = bsp_hist_phys(s_head, cnt, BSP_HIST_POINTS, i);
        rx_kbs_out[i] = s_ch[ch].rx_kbs[p];
        tx_kbs_out[i] = s_ch[ch].tx_kbs[p];
    }

    xSemaphoreGive(s_lock);
    return cnt;
}

uint16_t bsp_hist_copy(int ch, float *amp_out, float *volt_out)
{
    if (!s_ch || !s_lock || !amp_out || !volt_out) return 0;
    if (ch < 0 || ch >= BSP_MON_CH_NUM) return 0;

    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) != pdTRUE) return 0;

    uint16_t cnt = s_count;
    if (cnt > BSP_HIST_POINTS) cnt = BSP_HIST_POINTS;

    /* 展开成时间顺序（最老 → 最新），算法见 bsp_hist_phys（可单测）。 */
    for (uint16_t i = 0; i < cnt; i++) {
        uint16_t p = bsp_hist_phys(s_head, cnt, BSP_HIST_POINTS, i);
        amp_out[i]  = s_ch[ch].amp[p];
        volt_out[i] = s_ch[ch].volt[p];
    }

    xSemaphoreGive(s_lock);
    return cnt;
}

uint32_t bsp_hist_generation(void)
{
    return s_gen;
}

uint16_t bsp_hist_count(int ch)
{
    if (!s_ch || ch < 0 || ch >= BSP_MON_CH_NUM) return 0;
    return s_count;
}

float bsp_hist_max_amp(int ch)
{
    if (!s_ch || !s_lock || ch < 0 || ch >= BSP_MON_CH_NUM) return 0;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) != pdTRUE) return 0;

    float mx = 0;
    for (uint16_t i = 0; i < s_count; i++) {
        float v = s_ch[ch].amp[i];
        /* NAN 参与比较恒为 false，所以无效点自动被跳过 */
        if (v == v && v > mx) mx = v;
    }

    xSemaphoreGive(s_lock);
    return mx;
}
