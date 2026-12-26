/**
 * @file ui_cpu_stat.c
 * @brief 真实 CPU 占用率，供 LVGL 的 perf 角标显示
 *
 * ── 为什么不用 LVGL 自带的做法 ────────────────────────────────
 * LVGL 默认的 LV_SYSMON_GET_IDLE 是 lv_timer_get_idle()，它统计的是
 * "lv_timer_handler 里还剩多少空闲时间" —— 只是 **LVGL 自己的空转比例**，
 * 和整机 CPU 占用毫无关系。屏上写 30% 时实际可能 CPU 已经跑满，
 * 或者 LVGL 闲而 WiFi 在满载。这个数字会误导人。
 *
 * ── 正解：用 FreeRTOS 的运行时间统计 ─────────────────────────
 * 开 CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS 后，每个任务会累计
 * "自己占用了多少 tick"。把所有任务的运行时间加起来再除以总时间，
 * 就是真实的 CPU 占用率。空闲任务占比越高，CPU 越闲。
 *
 * 选 ESP_TIMER 作时钟源（1MHz），约 4290 秒溢出一次 ——
 * 我们用"两次采样之间的增量"，即使基数溢出，只要增量窗口
 * 远小于溢出周期，差值仍然正确。
 *
 * ── 为什么不用 vTaskGetRunTimeStats() ─────────────────────────
 * 那个函数返回人类可读的表格字符串，要额外分配缓冲、解析文本，
 * 每帧调用太重。uxTaskGetSystemState() 直接拿到数字，更适合高频采样。
 */

#include "lvgl.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "cpu";

/* 任务数上限。本项目实际约 12 个任务，留余量避免刚好卡边界。 */
#define CPU_STAT_MAX_TASKS  24

static TaskStatus_t s_tasks[CPU_STAT_MAX_TASKS];

/* 上一轮的累计运行时间总和，用来算增量。
 * 用 uint64 累加：单个 counter 是 32 位，但总和会很快超过 32 位范围。 */
static uint64_t s_last_total_run;
static uint32_t s_last_total_time;
static bool     s_inited;

/**
 * 采样一次并返回**自上次调用以来**的 CPU 占用率（0~100）。
 *
 * 语义上必须返回"区间占用"而不是"开机至今平均"：后者会把开机那一瞬间
 * 的峰值永久摊进分母，永远看不出当前是不是跑满了。LVGL 的 perf 角标
 * 每 1 秒左右调一次，正好符合这个语义。
 */
/* __attribute__((used))：这个函数只通过 lv_sysmon 的**块作用域声明**被引用
 * （不是头文件里的正式原型），加上 -ffunction-sections + --gc-sections 后
 * 容易被判为"无人引用"而丢弃。标 used 保证它留在目标文件里。 */
__attribute__((used))
uint32_t ui_cpu_get_idle_percent(void)
{
    /* 容量传 MAX_TASKS - 1 而不是 MAX_TASKS：
     * uxTaskGetSystemState 填满数组时返回的 n 就等于容量，无法区分
     * "刚好够"和"被截断"。留一格余量后，n == 容量即确定是截断。 */
    uint32_t n = uxTaskGetSystemState(s_tasks, CPU_STAT_MAX_TASKS - 1, NULL);
    if (n == 0 || n >= CPU_STAT_MAX_TASKS - 1) {
        ESP_LOGW(TAG, "任务列表被截断（n=%u），CPU 统计不可信", (unsigned)n);
        return 100;     /* 返回 100 = 全空闲，角标显示 0%，不显示假的高占用 */
    }

    /* 累计所有任务的运行时间（单位 = 运行统计时钟的 tick，这里是 1µs） */
    uint64_t total_run = 0;
    for (uint32_t i = 0; i < n; i++) {
        total_run += (uint64_t)s_tasks[i].ulRunTimeCounter;
    }

    /* 墙钟时间用同一个时基，保证分子分母同源。
     * esp_timer 正好也是 1MHz，和 RUN_TIME_STATS_USING_ESP_TIMER 一致。 */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);   /* 毫秒 */

    if (!s_inited) {
        s_last_total_run  = total_run;
        s_last_total_time = now;
        s_inited = true;
        return 100;                  /* 首次没有区间可算，先当全空闲 */
    }

    uint64_t d_run  = total_run - s_last_total_run;
    uint32_t d_time = (uint32_t)(now - s_last_total_time);

    s_last_total_run  = total_run;
    s_last_total_time = now;

    if (d_time == 0) return 100;

    /* 双核！ESP32-S3 是 2 核并行，同一段墙钟里两个核各自跑了 d_time。
     * 所以满负荷时 d_run ≈ 2 * d_time（单位：µs / 1000 → ms）。
     * 不乘这个 2，占用率会被算成一半，永远显示 50% 上下。 */
    uint64_t capacity = (uint64_t)d_time * 1000ULL * 2ULL;   /* µs */
    if (d_run >= capacity) return 0;                          /* 满载 */

    uint32_t used_pct = (uint32_t)((d_run * 100ULL) / capacity);
    return 100 - used_pct;       /* LVGL 要的是 idle%，不是 used% */
}

/* 供诊断：打一行简短统计 */
void ui_cpu_dump(void)
{
    char buf[128];
    uint32_t n = uxTaskGetSystemState(s_tasks, CPU_STAT_MAX_TASKS, NULL);
    snprintf(buf, sizeof(buf), "tasks=%u idle-metric=%u", (unsigned)n,
             (unsigned)ui_cpu_get_idle_percent());
    ESP_LOGI(TAG, "%s", buf);
}
