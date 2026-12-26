/**
 * @file ui_lv_mem.c
 * @brief 让 LVGL 的对象树走 PSRAM，帧缓冲仍留内部 RAM
 *
 * ── 为什么这么做 ────────────────────────────────────────────────
 * 6 个页面递归对象数实测 229 个（idle 14 / ports 56 / wave 57 /
 * perf 41 / wol 26 / settings 35）。真机是 32 位，每对象约 200 B，
 * 合计约 46 KB —— 而原 LVGL 池只有 64 KB（CONFIG_LV_MEM_SIZE_KILOBYTES），
 * 只剩 18 KB 余量给翻页期间的临时对象（toast、长按环、动画）。
 *
 * LVGL 分配失败是**静默的**（小部件画不出来，不报错），所以不能赌"刚好够"。
 *
 * ── 为什么对象树能进 PSRAM，帧缓冲不能 ────────────────────────
 * 两者的访问模式完全不同：
 *   · 帧缓冲：DMA 连续大块搬运，几 MB/s 持续占用带宽（ui_core.c 已实测：
 *     放 PSRAM 后 WiFi 高负载会抢带宽 → 掉帧）
 *   · 对象树：CPU 小块随机读，单次约 100ns，几千次/帧 → 亚毫秒级
 * 前者对 PSRAM 带宽压榨大，后者小。所以只把后者挪过去。
 *
 * ── 为什么不调 CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL ────────────
 * 那个参数影响的是全局 heap_caps 策略，会连带改变 lwIP/WiFi 的小块分配，
 * 属于范围外副作用。用 LVGL 自己的分配钩子做隔离，影响面最小。
 *
 * ── 关于 LV_STDLIB_CUSTOM ─────────────────────────────────────
 * Kconfig 选 CONFIG_LV_USE_CUSTOM_MALLOC 后，lv_conf_kconfig.h 把它映射成
 * LV_USE_STDLIB_MALLOC == LV_STDLIB_CUSTOM，此时 LVGL 只调用下面三个函数，
 * 不编译 builtin/clib 实现。所以这里是唯一的内存入口。
 */

#include "lvgl.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <stdint.h>
#include <stdbool.h>

static const char *TAG = "lvmem";

/* ── 分配策略：按大小分流（2026-12 改）──────────────────────────
 *
 * 背景：原来所有 LVGL 分配一律先进 PSRAM。画面正确但**滑动只有 17~26fps、
 * CPU 100%**。原因：DIRECT 模式下每帧要遍历对象树，229 个对象全在 PSRAM，
 * 每次读节点都 cache miss，累积起来就是几十毫秒。
 *
 * 而实测对象树总量只有 **约 46KB**（229 对象 × 200B），内部 RAM 有 162KB 空闲，
 * 完全放得下。（当初放 PSRAM 是因为旧方案用 LVGL 内置池，只有 64KB；
 * 现在走 heap_caps，不受那个限制。）
 *
 * 所以改成：
 *   · **小分配（≤4KB）走内部 RAM** —— 对象节点、样式、事件链表都在这个量级，
 *     它们是每帧遍历的热点，放内部 RAM 消除 cache miss。
 *   · **大分配（>4KB）仍走 PSRAM** —— 字体位图缓存、图片解码缓冲这类大块，
 *     放内部 RAM 会吃掉太多，且它们不是每帧随机访问。
 *   · 两边互相回退，任何一边不够都不会直接失败。
 *
 * 为什么不一刀切全放内部 RAM：字体缓存可能有几十到几百 KB，
 * 挤掉 WiFi/SPI 的 DMA 缓冲会导致更难查的故障。按大小分流最稳。
 */
#define LV_MEM_THRESHOLD    (4 * 1024)      /* 4KB 分界 */
#define LV_MEM_CAPS_PSRAM   (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define LV_MEM_CAPS_FALLBACK (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

/* 诊断计数：PSRAM 命中 vs 内部回退。
 * 回退次数持续增长说明 PSRAM 不够或碎片化，值得警惕 —— 因为回退吃的是
 * 本来就紧张的内部 RAM，那时就该考虑方案 B（扩池留内部）了。 */
static uint32_t s_n_psram;
static uint32_t s_n_fallback;
static size_t   s_peak_psram;      /* 单次分配峰值（非总量，粗略参考） */

/* LVGL 在 CUSTOM 模式下把整个内存模块交给使用方实现，
 * 除了三个 core 函数，还必须有 init/deinit 两个符号 —— 否则
 * lv_init.c 链接时找不到 lv_mem_init（实测 undefined reference）。
 *
 * 两者都为空实现：我们不维护自己的池（PSRAM 由 heap_caps 管理），
 * 所以没有"初始化池"或"清空池"的动作。这和 LVGL 自带的 CLIB 版一致。 */
void lv_mem_init(void)
{
    /* nothing to init */
}

void lv_mem_deinit(void)
{
    /* nothing to deinit —— 所有内存在 free 时归还 heap_caps */
}

void *lv_malloc_core(size_t size)
{
    /* size==0 时返回一小块真实内存，**不要返回 NULL**。
     * LVGL 的 lv_malloc(0) 会走 lv_malloc_core，但它对返回值的处理是
     * "NULL 即分配失败"；而某些内部路径（如空字符串、零长度缓冲区）
     * 确实会请求 0 字节。给 NULL 会被判成失败并打错误日志，
     * 给一块最小可用内存最安全。 */
    if (size == 0) size = 1;

    /* 一律先进 PSRAM。
     *
     * 曾试过"小分配(≤4KB)走内部 RAM 以消除对象树的 cache miss"，
     * 实测**滑动帧率没有明显提升**，却把内部 RAM 从 162KB 吃到 75KB
     * （最大连续块只剩 31KB），挤压 WiFi/SPI 的余量。
     * 说明滑动时的瓶颈是**逐像素绘制**（渐变/圆角/阴影/字体抗锯齿），
     * 不是对象树遍历 —— 所以回退到 PSRAM，把内部 RAM 留给 DMA 与协议栈。 */
    void *p = heap_caps_malloc(size, LV_MEM_CAPS_PSRAM);
    if (p) {
        s_n_psram++;
        if (size > s_peak_psram) s_peak_psram = size;
        return p;
    }

    /* PSRAM 失败时退回内部 RAM：宁可挤内部 RAM 也不让 UI 直接崩。
     * 真出现这条路，说明内存规划需要重新评估，所以警告要显眼。 */
    p = heap_caps_malloc(size, LV_MEM_CAPS_FALLBACK);
    if (p) {
        s_n_fallback++;
        ESP_LOGW(TAG, "PSRAM 分配 %u B 失败，回退内部 RAM（累计回退 %u 次）",
                 (unsigned)size, (unsigned)s_n_fallback);
        return p;
    }

    ESP_LOGE(TAG, "分配 %u B 失败：PSRAM 与内部 RAM 都不足", (unsigned)size);
    return NULL;
}

void *lv_realloc_core(void *p, size_t new_size)
{
    if (!p) return lv_malloc_core(new_size);
    if (new_size == 0) {
        heap_caps_free(p);
        return NULL;
    }

    /* heap_caps_realloc 会优先在原区域就地调整；跨区域时会搬运。
     * PSRAM 里扩容通常能就地做，因为对象树布局比较松散。 */
    void *np = heap_caps_realloc(p, new_size, LV_MEM_CAPS_PSRAM);
    if (np) return np;

    np = heap_caps_realloc(p, new_size, LV_MEM_CAPS_FALLBACK);
    if (np) {
        s_n_fallback++;
        ESP_LOGW(TAG, "realloc %u B 回退内部 RAM", (unsigned)new_size);
        return np;
    }

    /* 两个区域都失败时**保留原指针**：LVGL 的调用方会把 NULL 当成失败并
     * 放弃原数据，这里若顺手 free 掉会造成悬空访问。让调用方自己决定。 */
    ESP_LOGE(TAG, "realloc %u B 失败，保留原内存", (unsigned)new_size);
    return NULL;
}

void lv_free_core(void *p)
{
    /* heap_caps_free 能自己判断指针属于哪个区域，不需要跟踪来源。
     * （若将来改成自定义池才需要，现在不必。） */
    heap_caps_free(p);
}

/* ── 诊断接口，供 ui_core 在启动时与内存不足时打印 ── */
void ui_lv_mem_stats(uint32_t *psram_allocs, uint32_t *fallbacks, size_t *peak)
{
    if (psram_allocs) *psram_allocs = s_n_psram;
    if (fallbacks)    *fallbacks    = s_n_fallback;
    if (peak)         *peak         = s_peak_psram;
}

void ui_lv_mem_dump(void)
{
    ESP_LOGI(TAG, "LVGL 分配：PSRAM %u 次 / 内部回退 %u 次 / 单次峰值 %u B",
             (unsigned)s_n_psram, (unsigned)s_n_fallback, (unsigned)s_peak_psram);
    ESP_LOGI(TAG, "PSRAM 空闲：%u KB（最大连续 %u KB）",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
    ESP_LOGI(TAG, "内部 RAM 空闲：%u KB（最大连续 %u KB）",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024));
}
