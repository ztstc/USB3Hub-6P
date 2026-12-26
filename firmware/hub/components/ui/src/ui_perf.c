#include "ui_perf.h"

#include "esp_timer.h"
#include "esp_heap_caps.h"
#include <stdio.h>

typedef struct {
    uint32_t count, last, max;
    uint64_t sum;
} perf_bucket_t;

static perf_bucket_t s_loop, s_lv, s_render, s_flush, s_touch;
static perf_bucket_t s_flush_te, s_flush_wait;
static perf_bucket_t s_flush_copy, s_flush_send;
static perf_bucket_t s_area;
static perf_bucket_t s_stage;
static uint16_t s_render_trace[16];
static uint32_t s_render_trace_i;

static void add(perf_bucket_t *b, uint32_t us)
{
    b->count++;
    b->last = us;
    b->sum += us;
    if (us > b->max) b->max = us;
}

static uint32_t avg(const perf_bucket_t *b)
{
    return b->count ? (uint32_t)(b->sum / b->count) : 0u;
}

void ui_perf_loop(uint32_t us) { add(&s_loop, us); }
void ui_perf_lv(uint32_t us) { add(&s_lv, us); }
void ui_perf_render(uint32_t us)
{
    add(&s_render, us);
    s_render_trace[s_render_trace_i & 15u] = (uint16_t)((us + 500u) / 1000u);
    s_render_trace_i++;
}
void ui_perf_flush(uint32_t us) { add(&s_flush, us); }
void ui_perf_flush_detail(uint32_t te_us, uint32_t wait_us)
{
    add(&s_flush_te, te_us);
    add(&s_flush_wait, wait_us);
}
void ui_perf_flush_cpu_detail(uint32_t copy_us, uint32_t send_us)
{
    add(&s_flush_copy, copy_us);
    add(&s_flush_send, send_us);
}
void ui_perf_touch(uint32_t us) { add(&s_touch, us); }
void ui_perf_area(uint32_t pixels) { add(&s_area, pixels); }
void ui_perf_stage(uint32_t us) { add(&s_stage, us); }

void ui_perf_reset(void)
{
    perf_bucket_t zero = { 0 };
    s_loop = s_lv = s_render = s_flush = s_touch = zero;
    s_flush_te = s_flush_wait = zero;
    s_flush_copy = s_flush_send = zero;
    s_area = zero;
    s_stage = zero;
}

void ui_perf_json(char *out, size_t cap)
{
    if (!out || cap == 0) return;
    uint32_t uptime_ms = (uint32_t)(esp_timer_get_time() / 1000);
    int n = snprintf(out, cap,
             "{\"t\":\"perf\",\"uptime_ms\":%u,"
             "\"loop\":{\"n\":%u,\"avg\":%u,\"max\":%u,\"last\":%u},"
             "\"lv\":{\"n\":%u,\"avg\":%u,\"max\":%u,\"last\":%u},"
             "\"render\":{\"n\":%u,\"avg\":%u,\"max\":%u,\"last\":%u},"
             "\"flush\":{\"n\":%u,\"avg\":%u,\"max\":%u,\"last\":%u,\"te_avg\":%u,\"wait_avg\":%u,\"copy_avg\":%u,\"send_avg\":%u},"
             "\"touch\":{\"n\":%u,\"avg\":%u,\"max\":%u,\"last\":%u},"
             "\"area\":{\"n\":%u,\"avg\":%u,\"max\":%u},"
             "\"mem\":{\"int_free\":%u,\"psram_free\":%u},"
             "\"stage\":{\"n\":%u,\"avg\":%u,\"max\":%u}}",
             (unsigned)uptime_ms,
             (unsigned)s_loop.count, (unsigned)avg(&s_loop), (unsigned)s_loop.max, (unsigned)s_loop.last,
             (unsigned)s_lv.count, (unsigned)avg(&s_lv), (unsigned)s_lv.max, (unsigned)s_lv.last,
             (unsigned)s_render.count, (unsigned)avg(&s_render), (unsigned)s_render.max, (unsigned)s_render.last,
             (unsigned)s_flush.count, (unsigned)avg(&s_flush), (unsigned)s_flush.max, (unsigned)s_flush.last,
             (unsigned)avg(&s_flush_te), (unsigned)avg(&s_flush_wait),
             (unsigned)avg(&s_flush_copy), (unsigned)avg(&s_flush_send),
             (unsigned)s_touch.count, (unsigned)avg(&s_touch), (unsigned)s_touch.max, (unsigned)s_touch.last,
             (unsigned)s_area.count, (unsigned)avg(&s_area), (unsigned)s_area.max,
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
             (unsigned)s_stage.count, (unsigned)avg(&s_stage), (unsigned)s_stage.max);
    if (n > 0 && out[n - 1] == '}') n--;   /* 先去掉外层右括号，追加rtrace后再闭合 */
    if (n > 0 && (size_t)n + 150 < cap) {
        int m = n;
        m += snprintf(out + m, cap - (size_t)m, ",\"rtrace\":[");
        for (int i = 0; i < 16; i++) {
            uint32_t idx = (s_render_trace_i + (uint32_t)i) & 15u;
            m += snprintf(out + m, cap - (size_t)m, "%s%u", i ? "," : "",
                          (unsigned)s_render_trace[idx]);
        }
        snprintf(out + m, cap - (size_t)m, "]}");
    }
}
