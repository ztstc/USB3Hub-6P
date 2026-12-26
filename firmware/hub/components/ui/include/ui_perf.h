#pragma once

#include <stddef.h>
#include <stdint.h>

/* Lightweight UI performance counters exposed via HID debug command `perf`.
 * Counters are cumulative since boot (or ui_perf_reset()). All times are µs. */
void ui_perf_loop(uint32_t us);
void ui_perf_lv(uint32_t us);
void ui_perf_render(uint32_t us);
void ui_perf_flush(uint32_t us);
void ui_perf_flush_detail(uint32_t te_us, uint32_t wait_us);
void ui_perf_flush_cpu_detail(uint32_t copy_us, uint32_t send_us);
void ui_perf_touch(uint32_t us);
void ui_perf_area(uint32_t pixels);
void ui_perf_stage(uint32_t us);
void ui_perf_reset(void);
void ui_perf_json(char *out, size_t cap);
