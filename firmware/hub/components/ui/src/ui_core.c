/**
 * @file ui_core.c
 * @brief LVGL 接入层实现
 *
 * 关键取舍（都有实测依据，改动前先看注释）：
 *
 * ① **单缓冲当两缓冲用（partial 模式）**
 *    LVGL 9 的 partial 模式允许只传屏幕的一条横带，flush 回调里画一次即可。
 *    这里给 40 行的带（560×40×2 = 44.8 KB），约整屏的 24%：
 *    带越长每帧的 flush 次数越少，但又要留 RAM 给 WiFi/LVGL 其他部分。
 *    缓冲必须 MALLOC_CAP_DMA + INTERNAL：QSPI 刷屏走 DMA，指向 PSRAM 的
 *    缓冲虽然 S3 支持，但在 WiFi 高负载时会和 PSRAM 抢带宽，实测掉帧。
 *
 * ② **flush 同步**
 *    esp_lcd_panel_draw_bitmap 会阻塞到传输结束，所以画完直接
 *    lv_display_flush_ready()。不做异步是为了避免"上一帧还没刷完下一帧就来"
 *    把缓冲内容覆盖掉 —— 单缓冲做异步必须再配一个信号量，得不偿失。
 *
 * ④ **对象树走 PSRAM，帧缓冲留内部**（见 ui_lv_mem.c）
 *   6 页共 229 个对象，32 位下约 46 KB，原 64 KB 池只剩 18 KB 余量，
 *   而 LVGL 分配失败是静默的（小部件画不出来、不报错）。所以用
 *   CONFIG_LV_USE_CUSTOM_MALLOC + heap_caps_malloc(MALLOC_CAP_SPIRAM)。
 *   **帧缓冲不在此列**：它走 DMA 连续大块，放 PSRAM 会被 WiFi 抢带宽（见 ①）。
 *
 * ③ **任务绑 core 1**
 *    core 0 上是 WiFi + 采集任务；LVGL 渲染一帧约 9.5 ms 连续占 CPU，
 *    放 core 0 会拖长 WiFi 的收发延迟。这是 docs/双核与资源分配.md 的结论。
 *
 * ④ **只在 ui_loop_task 里调用 lv_***
 *    LVGL 非线程安全。其他任务要改界面只能 ui_post() 投递，不要直接碰 lv_*。
 */

#include "ui_core.h"
#include "ui_indev.h"
#include "ui_state.h"
#include "ui_actions.h"
#include "ui_widgets.h"
#include "ui_shell.h"
#include "ui_pages.h"
#include "ui_boot.h"
#include "ui_perf.h"

#include "bsp_display.h"
#include "bsp_touch.h"
#include "bsp_board.h"
#include "bsp_hub.h"
#include "bsp_power.h"
#include "hostlink.h"
#include "weather_http.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_heap_caps.h"
#include <string.h>

static const char *TAG = "ui";

static void ui_debug_render_probe_run(void);
void ui_debug_dump_shot_hid(int step);

/* 40 行 ≈ 整屏 24%：次数与 RAM 的折中（见文件头 ①） */
#define UI_BUF_LINES   40

static lv_display_t *s_disp;

/* 自动息屏：只在电脑（上行）离线时计时；有触摸立即唤醒并重置。 */
static bool     s_screen_off;
static uint32_t s_last_input_ms;
static bool     s_prev_touch;
static volatile int s_dbg_screen_req = -1;   /* 调试：强制息屏/点亮 */

/* 当前绘图缓冲（DIRECT 模式，内容始终是完整一屏）。
 * 供调试期从串口导出画面用，见 ui_debug_get_fb()。 */
static uint16_t *s_fb;
static bool          s_running;
static TaskHandle_t  s_task;

/* 跨任务投递：其他任务通过 ui_post() 让 UI 任务执行动作 */
typedef struct {
    void (*fn)(void *arg);
    void *arg;
} ui_post_t;
static QueueHandle_t s_q;

/* ── 自动化调试通道（见 hostlink 的 {"t":"dbg",...}）─────────────
 *
 * 所有 lv_* 都必须在 UI 任务里跑。hostlink 的接收任务只把"意图"
 * 塞进 s_dbg_q，由 ui_loop_task 在帧间执行。这样截图能保证是渲染完的
 * 整屏，点击/滑动也能按帧推进（而不是阻塞 UI 任务）。
 */
typedef enum {
    UI_DBG_NONE = 0,
    UI_DBG_TAP,
    UI_DBG_HOLD,
    UI_DBG_TAP_TEXT,
    UI_DBG_SWIPE,
    UI_DBG_SHOT,
    UI_DBG_HITS,
    UI_DBG_STATE,
    UI_DBG_RENDER,
    UI_DBG_SHOT_HID,
} ui_dbg_type_t;

typedef struct {
    ui_dbg_type_t type;
    int x, y, x2, y2, ms, step;
    char text[48];
} ui_dbg_cmd_t;

static QueueHandle_t s_dbg_q;
static volatile bool s_dumping;

/* 自动操作状态机：每帧推进一点，让 LVGL 有机会处理 PRESSED/PRESSING/RELEASED */
static struct {
    int  type;              /* 0=空闲 1=点按 2=滑动 */
    bool pressed;
    uint32_t t0;
    bool sim_release_pending;
    uint32_t sim_release_t;
    int  x, y, x2, y2, ms;
} s_auto;

bool ui_debug_busy(void) { return s_dumping; }

/* ---------------- 显示 ---------------- */

/* ── 帧时间测量 ──────────────────────────────────────────────
 * 用途：验证"对象树放 PSRAM"是否拖慢了渲染。
 * 基线（对象树在内部 RAM、64KB 池时）约 9.5 ms/帧。
 *
 * 判定标准：
 *   < 16 ms  → 60fps 不受影响，PSRAM 方案可继续
 *   ≥ 16 ms  → 明显掉帧，退回"扩池留内部"或"只留 3 页"
 *
 * 用 RENDER_START / RENDER_READY 一对事件，包住"计算 + 绘制"整段
 * （不含 DMA 传输，因为 flush_cb 里的 draw_bitmap 是同步阻塞的，
 *  两种方案下这部分开销相同，不构成差异来源）。
 *
 * 只统计前 N 帧的平均值：首帧包含字库/图片缓存建立，会明显偏高，
 * 混进去会误判。 */
#define FRAME_STAT_SAMPLES 60
static int64_t s_frame_t0;
static int64_t s_frame_sum;
static int     s_frame_cnt;
static int64_t s_last_render_us;

static void frame_stat_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_RENDER_START) {
        s_frame_t0 = esp_timer_get_time();
    } else if (code == LV_EVENT_RENDER_READY) {
        if (s_frame_t0 == 0) return;            /* 没收到 START，忽略 */
        int64_t dt = esp_timer_get_time() - s_frame_t0;
        s_frame_t0 = 0;
        s_last_render_us = dt;                 /* 最新一帧，供 render 探针读 */
        ui_perf_render((uint32_t)dt);
        if (s_frame_cnt >= FRAME_STAT_SAMPLES) return;

        s_frame_sum += dt;
        if (++s_frame_cnt == FRAME_STAT_SAMPLES) {
            ESP_LOGI(TAG, "渲染耗时：前 %d 帧平均 %.2f ms（对象树在 PSRAM）",
                     FRAME_STAT_SAMPLES, (double)s_frame_sum / (FRAME_STAT_SAMPLES * 1000.0));
            ui_lv_mem_dump();                   /* 顺带打一份内存分布 */
        }
    }
}

/* 调试计数：确认 flush 真的被调用。
 * 为什么需要它：筛"有背光无画面"时，flush 有没有跑是**软件/硬件的分水岭** ——
 * 没跑 = LVGL 认为没有脏区（软件问题）；跑了没画面 = 传输/面板问题（硬件）。
 * 这个计数成本极低（两个自增），保留在正式固件里也值得：
 * 出问题时能一眼看出渲染链路死在哪。 */
static uint32_t s_flush_cnt;
static uint32_t s_flush_px;

/* 异步刷屏：UI 任务只把“整帧 buffer”投递给 flush worker，立即返回，
 * worker 在 core0 做 PSRAM -> 内部 RAM 交换 + QSPI DMA，完成后
 * lv_display_flush_ready()。双 framebuffer 让 UI 可以同时渲染下一帧。 */
typedef struct {
    lv_display_t *disp;
    uint8_t      *px_map;
} ui_flush_job_t;

static QueueHandle_t s_flush_q;
static volatile bool  s_flush_async;

static void ui_flush_worker(void *arg)
{
    (void)arg;
    for (;;) {
        ui_flush_job_t job;
        if (xQueueReceive(s_flush_q, &job, portMAX_DELAY) != pdTRUE) continue;

        /* QSPI 只能整帧顺序写；DIRECT 的 px_map 始终是整屏内容。 */
        uint32_t flush_t0 = (uint32_t)esp_timer_get_time();
        esp_err_t err = bsp_display_draw_bitmap(0, 0, UI_H_RES, UI_V_RES, job.px_map);
        ui_perf_flush((uint32_t)esp_timer_get_time() - flush_t0);
        ui_perf_flush_detail(bsp_display_last_te_us(), bsp_display_last_wait_us());
        ui_perf_flush_cpu_detail(bsp_display_last_copy_us(), bsp_display_last_send_us());
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "async flush failed: %s", esp_err_to_name(err));
        }
        lv_display_flush_ready(job.disp);
    }
}

/* CH637 在电脑开关机后 SMBus 可能整片无应答；清总线/I2C 重建有时也唤不醒，
 * 而 ESP32 软复位后重新枚举 USB-Serial/JTAG 可以恢复（实测有效）。
 * 没有硬件 RESET# 时，软复位无法重置 CH637 本体，反复重启只会扩大
 * SMBus 被撞锁的概率。因此现在不再自动软复位，交由 bsp_hub 的
 * 强制清总线/重初始化每 10 秒重试。 */
RTC_NOINIT_ATTR static uint32_t s_hub_reboot_magic;
RTC_NOINIT_ATTR static uint32_t s_hub_reboot_attempts;
#define HUB_REBOOT_MAGIC 0x48554231u
#define HUB_REBOOT_MAX_ATTEMPTS 0u
static uint32_t s_hub_bad_since;
static bool s_hub_reboot_gave_up;

static void hub_link_recover_tick(void)
{
    if (s_hub_reboot_magic != HUB_REBOOT_MAGIC) {
        s_hub_reboot_magic = HUB_REBOOT_MAGIC;
        s_hub_reboot_attempts = 0;
    }
    const bsp_state_t *st = bsp_board_state();
    const hostlink_state_t *h = hostlink_state();
    bool hub_up = st && (st->hub.upstream_u2 || st->hub.upstream_u3 ||
                         st->hub.upstream_speed != HUB_SPD_NONE);
    if (hub_up) {
        s_hub_reboot_attempts = 0;
        s_hub_reboot_gave_up = false;
        s_hub_bad_since = 0;
        return;
    }
    if (!h || !h->usb) {          /* 电脑真关机 / USB 未接入，不要重启 */
        s_hub_bad_since = 0;
        s_hub_reboot_attempts = 0;
        s_hub_reboot_gave_up = false;
        return;
    }
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!s_hub_bad_since) s_hub_bad_since = now ? now : 1;
    if (now - s_hub_bad_since >= 3000 && !s_hub_reboot_gave_up) {
        s_hub_reboot_gave_up = true;
        ESP_LOGE(TAG, "CH637 持续无应答，不自动软复位；由 bsp_hub 周期重建 SMBus");
    }
}

/* “电脑开机/关机”自动化由 HUB 固件自己完成：上位机在关机瞬间可能已经被
 * 结束，或者 HUB 因 CH637 恢复而重启，依赖上位机发页面指令不可靠。
 * 电脑在线 = USB 串口链路在，或 CH637 上行在；只关闭上位机时 USB 上行
 * 仍在，不会误触发关机规则。 */
static int s_pc_last_online = -1;   /* -1=还没判断；0=离线；1=在线 */
static bool s_pc_page_pending;
static uint32_t s_pc_page_since;
static int s_pc_page_target;
static uint32_t s_pc_page_delay;
static int s_pc_raw_online = -1;
static uint32_t s_pc_raw_since;

static bool pc_auto_page_visible(int p)
{
    return p >= 0 && p < UI_SHELL_PAGES &&
           (ui_state()->page_mask & (1u << p));
}

static void pc_power_automation_tick(void)
{
    const hostlink_state_t *h = hostlink_state();
    const bsp_state_t *st = bsp_board_state();
    bool hub_up = st && (st->hub.upstream_u2 || st->hub.upstream_u3 ||
                         st->hub.upstream_speed != HUB_SPD_NONE);
    (void)h;
    /* 电脑在线不能只依赖 tud_mounted（主板 USB 待机供电时电脑关机后它仍为 true），
     * 也不能依赖上位机心跳（用户不运行上位机时永远 false）。
     * USB 总线活跃（mounted 且未 suspend/SOF 正常）独立于上位机，能同时覆盖两种场景。 */
    bool online = hostlink_usb_bus_active() || hub_up;
    int cur = online ? 1 : 0;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    /* 防抖：USB 枚举/省电抖动可能短暂 suspend，状态稳定 1 秒再触发页面规则。 */
    if (cur != s_pc_raw_online) {
        s_pc_raw_online = cur;
        s_pc_raw_since = now ? now : 1;
    }
    if (s_pc_last_online < 0) {
        s_pc_last_online = cur;
        if (online) {
            int p = ui_state()->startup_page;
            if (pc_auto_page_visible(p)) {
                s_pc_page_pending = true;
                s_pc_page_target = p;
                s_pc_page_delay = (uint32_t)ui_state()->startup_delay;
                s_pc_page_since = now ? now : 1;
            } else if (p >= 0) {
                ESP_LOGW(TAG, "开机自动化目标页 %d 已隐藏，跳过", p);
            }
        }
        return;
    }
    if (cur != s_pc_last_online && now - s_pc_raw_since < 1000u) return;
    if (cur != s_pc_last_online) {
        s_pc_last_online = cur;
        s_pc_page_pending = false;
        int p = online ? ui_state()->startup_page : ui_state()->shutdown_page;
        int d = online ? ui_state()->startup_delay : ui_state()->shutdown_delay;
        if (pc_auto_page_visible(p)) {
            s_pc_page_pending = true;
            s_pc_page_target = p;
            s_pc_page_delay = (d < 0) ? 0 : (uint32_t)d;
            if (s_pc_page_delay > 300) s_pc_page_delay = 300;
            s_pc_page_since = now ? now : 1;
            ESP_LOGI(TAG, "电脑%s，将在 %u 秒后自动切到页面 %d",
                     online ? "上线" : "离线", (unsigned)s_pc_page_delay, p);
        } else if (p >= 0) {
            ESP_LOGW(TAG, "电脑开关机自动化目标页 %d 已隐藏，跳过", p);
        }
    }
    if (s_pc_page_pending && now - s_pc_page_since >= s_pc_page_delay * 1000u) {
        s_pc_page_pending = false;
        ESP_LOGI(TAG, "执行电脑开关机自动化：切换到页面 %d", s_pc_page_target);
        ui_shell_go_page((ui_page_t)s_pc_page_target);
    }
}

static void auto_off_tick(void)
{
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);

    if (s_dbg_screen_req >= 0) {
        int off = s_dbg_screen_req;
        s_dbg_screen_req = -1;
        s_screen_off = off ? true : false;
        if (off) bsp_display_backlight(false);
        else     bsp_display_set_brightness((uint8_t)ui_state_bright_pct());
        s_last_input_ms = now;
        return;
    }
    uint16_t tx = 0, ty = 0;
    bool pressed = false;
    ui_indev_last_point(&tx, &ty, &pressed);

    if (pressed && !s_prev_touch) {
        s_last_input_ms = now;
        if (s_screen_off) {
            s_screen_off = false;
            bsp_display_set_brightness((uint8_t)ui_state_bright_pct());
            ui_shell_ignore_next_touch();
            ESP_LOGI(TAG, "触摸唤醒屏幕");
        }
    }
    s_prev_touch = pressed;

    if (s_screen_off) return;

    ui_state_t *us = ui_state();
    if (us->off_idx >= 3) return;             /* 永不 */

    const bsp_state_t *st = bsp_board_state();
#if BSP_BOARD_HAS_HUB_IC
    bool pc_online = (st->hub.upstream_speed != HUB_SPD_NONE) ||
                     st->hub.upstream_u2 || st->hub.upstream_u3;
#else
    /* demo 板没有真实 CH637；bsp_board 的“上行在线”是演示数据。
     * 自动息屏必须按真实“电脑离线”语义走，所以 demo 直接视为离线。 */
    bool pc_online = false;
    (void)st;
#endif
    /* CH637 的上行连接位有时会因 USB 链路省电/瞬时读取抖动变 false，
     * 但电脑其实仍在运行、上位机心跳也正常。上位机在线同样说明电脑在线，
     * 不能只凭 CH637 一个来源就进入息屏倒计时。 */
    if (!pc_online && hostlink_is_online()) pc_online = true;
    if (pc_online) {
        /* 电脑在线时不允许自动息屏；同时重置计时，避免拔线瞬间立即黑屏 */
        s_last_input_ms = now;
        return;
    }

    static const uint32_t timeout_ms[3] = { 5 * 60 * 1000, 10 * 60 * 1000, 30 * 60 * 1000 };
    uint32_t timeout = timeout_ms[us->off_idx < 3 ? us->off_idx : 0];
    if (now - s_last_input_ms >= timeout) {
        s_screen_off = true;
        bsp_display_backlight(false);
        ESP_LOGI(TAG, "自动息屏（%u 分钟无操作，PC 离线）",
                 (unsigned)(timeout / 60000));
    }
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    s_flush_cnt++;
    uint32_t flush_area_px = (uint32_t)(area->x2 - area->x1 + 1) * (uint32_t)(area->y2 - area->y1 + 1);
    s_flush_px += flush_area_px;
    ui_perf_area(flush_area_px);

    /* 首帧 + 第 100 帧各打一次，避免刷屏 */
    if (s_flush_cnt == 1) {
        ESP_LOGI(TAG, "首帧 flush：area=(%d,%d)-(%d,%d)",
                 (int)area->x1, (int)area->y1, (int)area->x2, (int)area->y2);
    } else if (s_flush_cnt == 100) {
        ESP_LOGI(TAG, "已刷 %u 帧，累计 %u 像素",
                 (unsigned)s_flush_cnt, (unsigned)s_flush_px);
    }
    /* 双缓冲时 px_map 就是当前最新整帧；截图/调试读它。
     * flush 完成后 worker 才 ready，LVGL 不会复用这块 buffer。 */
    s_fb = (uint16_t *)px_map;

    if (s_flush_async && s_flush_q) {
        ui_flush_job_t job = { .disp = disp, .px_map = px_map };
        /* 双 buffer 最多 2 帧在途；队列 4 深，正常不会阻塞。
         * 这里用 portMAX_DELAY，宁可 UI 等一下，也不允许 worker
         * 和同步 fallback 同时操作同一套 band buffer。 */
        if (xQueueSend(s_flush_q, &job, portMAX_DELAY) == pdTRUE) {
            return;
        }
    }

    /* 单缓冲 fallback：同步刷 */
    /* LVGL 9 的 area 是闭区间，esp_lcd 要开区间，所以 x2/y2 +1。 */
    bsp_display_draw_bitmap(area->x1, area->y1, area->x2 + 1, area->y2 + 1, px_map);
    lv_display_flush_ready(disp);
}

void ui_debug_screen_force(int off)
{
    s_dbg_screen_req = off ? 1 : 0;
}

/* LVGL 的毫秒时基直接取 esp_timer，不额外起一个 1kHz 定时器 */
static uint32_t tick_cb(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* 页面入口由 ui_pages.c 提供。
 *
 * ⚠ 这里**不能**用 __attribute__((weak))：弱引用不会迫使链接器从
 * libui.a 里拉取 ui_pages.c.obj，结果是"函数指针非空但实现没链进来"，
 * 运行到 if (ui_pages_init) 看似成立、实际跳到 0 地址或空实现。
 * 实测现象：字库与端口页全部编译成功，但 bin 大小一个字节都没变、
 * map 里搜不到 ui_ports_build —— 就是弱引用把整个页面模块"藏"掉了。
 *
 * 页面模块缺失应该在**链接期**报错，而不是在运行期静默失败。 */
extern void ui_pages_init(void);

/* ---------------- 自动化调试（点击/滑动/截图/命中框） ---------------- */

static uint32_t dbg_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/** 收集一个对象子树里第一段非空文字（用于自动化的可读标识） */
static void first_text_rec(lv_obj_t *o, char *out, size_t cap)
{
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *t = lv_label_get_text(o);
        if (t && t[0]) {
            size_t n = strlen(t);
            if (n >= cap) n = cap - 1;
            memcpy(out, t, n);
            out[n] = 0;
            /* 多行文字只留第一行，日志更好读 */
            for (size_t i = 0; i < n; i++) if (out[i] == '\n' || out[i] == '\r') { out[i] = ' '; }
            return;
        }
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        first_text_rec(lv_obj_get_child(o, i), out, cap);
        if (out[0]) return;
    }
}

/** 子树里是否有文字包含 needle */
static bool text_contains_rec(lv_obj_t *o, const char *needle)
{
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *t = lv_label_get_text(o);
        if (t && t[0] && strstr(t, needle)) return true;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        if (text_contains_rec(lv_obj_get_child(o, i), needle)) return true;
    }
    return false;
}

/** 递归找"文字匹配、可点击、面积最小"的控件 —— 越小说明越贴近按钮本身 */
static lv_obj_t *find_click_rec(lv_obj_t *o, const char *needle,
                                lv_obj_t **best, int *best_area, bool is_root)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int w = a.x2 - a.x1 + 1, h = a.y2 - a.y1 + 1;

    bool usable = lv_obj_is_visible(o)
                  && lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE)
                  && !is_root
                  && w > 0 && h > 0
                  && w < UI_H_RES && h < UI_V_RES
                  && a.x1 >= 0 && a.y1 >= 0 && a.x2 < UI_H_RES && a.y2 < UI_V_RES;

    if (usable && text_contains_rec(o, needle)) {
        int area = w * h;
        if (!*best || area < *best_area) {
            *best = o;
            *best_area = area;
        }
    }

    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        find_click_rec(lv_obj_get_child(o, i), needle, best, best_area, false);
    }
    return *best;
}

/** 打印所有可点控件（坐标是屏幕绝对坐标，可直接当触点用） */
static void dump_hits_rec(lv_obj_t *o, bool is_root)
{
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int w = a.x2 - a.x1 + 1, h = a.y2 - a.y1 + 1;

    if (!is_root
        && lv_obj_is_visible(o)
        && lv_obj_has_flag(o, LV_OBJ_FLAG_CLICKABLE)
        && w > 0 && h > 0 && w < UI_H_RES && h < UI_V_RES
        && a.x1 >= 0 && a.y1 >= 0 && a.x2 < UI_H_RES && a.y2 < UI_V_RES) {
        char txt[40] = "";
        first_text_rec(o, txt, sizeof(txt));
        printf("DBG hit x=%d y=%d w=%d h=%d text=\"%s\"\n",
               (int)a.x1, (int)a.y1, w, h, txt);
    }

    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) {
        dump_hits_rec(lv_obj_get_child(o, i), false);
    }
}

/** 当前子页的可读名字（自动化测试断言用；builder 指针本身没法直接打印） */
static const char *dbg_sub_name(void)
{
    if (!ui_shell_in_sub()) return "-";
    if (ui_shell_sub_is(ui_page_build_lang))        return "lang";
    if (ui_shell_sub_is(ui_page_build_wifi))        return "wifi";
    if (ui_shell_sub_is(ui_page_build_wifi_prov))   return "wifi-prov";
    if (ui_shell_sub_is(ui_page_build_weather))     return "weather";
    if (ui_shell_sub_is(ui_page_build_city))        return "city";
    if (ui_shell_sub_is(ui_page_build_bright))      return "bright";
    if (ui_shell_sub_is(ui_page_build_portstate))   return "portstate";
    if (ui_shell_sub_is(ui_page_build_about))       return "about";
    if (ui_shell_sub_is(ui_page_build_update))      return "update";
    if (ui_shell_sub_is(ui_page_build_fault))       return "fault";
    return "?";
}

static void dbg_execute(const ui_dbg_cmd_t *c)
{
    lv_obj_t *scr = lv_screen_active();
    if (!scr) return;

    switch (c->type) {
    case UI_DBG_TAP:
    case UI_DBG_HOLD:
        s_auto.sim_release_pending = false;
        s_auto.type = 1;
        s_auto.pressed = false;
        s_auto.x = c->x; s_auto.y = c->y;
        s_auto.ms = (c->ms > 0) ? c->ms : 60;
        printf("DBG %s queued x=%d y=%d ms=%d\n",
               c->type == UI_DBG_HOLD ? "hold" : "tap", c->x, c->y, s_auto.ms);
        break;

    case UI_DBG_TAP_TEXT: {
        lv_obj_update_layout(scr);
        lv_obj_t *best = NULL;
        int best_area = 0;
        find_click_rec(scr, c->text, &best, &best_area, true);
        if (best) {
            lv_area_t a;
            lv_obj_get_coords(best, &a);
            s_auto.sim_release_pending = false;
            s_auto.type = 1;
            s_auto.pressed = false;
            s_auto.x = (a.x1 + a.x2) / 2;
            s_auto.y = (a.y1 + a.y2) / 2;
            printf("DBG tap_text \"%s\" -> x=%d y=%d w=%d h=%d\n",
                   c->text, s_auto.x, s_auto.y,
                   (int)(a.x2 - a.x1 + 1), (int)(a.y2 - a.y1 + 1));
        } else {
            printf("DBG tap_text not_found \"%s\"\n", c->text);
        }
        break;
    }

    case UI_DBG_SWIPE:
        s_auto.sim_release_pending = false;
        s_auto.type = 2;
        s_auto.pressed = false;
        s_auto.t0 = 0;
        s_auto.x = c->x; s_auto.y = c->y;
        s_auto.x2 = c->x2; s_auto.y2 = c->y2;
        s_auto.ms = c->ms > 0 ? c->ms : 250;
        printf("DBG swipe queued (%d,%d)->(%d,%d) %dms\n",
               c->x, c->y, c->x2, c->y2, s_auto.ms);
        break;

    case UI_DBG_SHOT:
        ui_debug_dump_shot(c->step);
        break;

    case UI_DBG_SHOT_HID:
        ui_debug_dump_shot_hid(c->step);
        break;

    case UI_DBG_HITS:
        lv_obj_update_layout(scr);
        printf("DBG hits_begin\n");
        dump_hits_rec(scr, true);
        printf("DBG hits_end\n");
        break;

    case UI_DBG_STATE: {
        ui_state_t *us = ui_state();
        weather_data_t wd;
        bool has_w = weather_get(&wd) && wd.shi[0];
        uint16_t tx = 0, ty = 0; bool tpressed = false;
        ui_indev_last_point(&tx, &ty, &tpressed);
        printf("DBG state page=%d in_sub=%d sub=%s bright=%d off=%d city=%s sel_port=%d wave=%d reset_done=%d charge=%u auto=%d dcity=%s wcity=%s wtemp=%.1f snap=%d snapok=%d touch=%u,%u,%d async=%d screenoff=%d\n",
               ui_shell_cur_page(), ui_shell_in_sub() ? 1 : 0, dbg_sub_name(),
               us->bright, us->off_idx, ui_state_city(), us->sel_port, us->wave_mode,
               us->reset_done_port,
               (unsigned)bsp_power_charge_mah(us->sel_port),
               us->ip_auto, ui_state_display_city(),
               has_w ? wd.shi : "--", has_w ? (double)wd.temp_c : 0.0,
               ui_shell_snap_ready() ? 1 : 0,
               ui_shell_snap_ok_count(),
               (unsigned)tx, (unsigned)ty, tpressed ? 1 : 0,
               s_flush_async ? 1 : 0, s_screen_off ? 1 : 0);
        break;
    }

    case UI_DBG_RENDER:
        ui_debug_render_probe_run();
        break;

    default:
        break;
    }
}

/** 每帧在 lv_timer_handler 之前推进注入的触摸 */
static void dbg_autopilot_tick(void)
{
    uint32_t now = dbg_now_ms();
    /* 自动点按/滑动结束后让 LVGL 处理完 RELEASED，再自动关掉模拟触点；
     * 之前 s_sim_on 一直保持 true，只有重启才能恢复真实屏幕触摸。 */
    if (s_auto.sim_release_pending &&
        now - s_auto.sim_release_t >= 80u) {
        ui_indev_sim_set(0, 0, 0, -1);
        s_auto.sim_release_pending = false;
    }
    if (s_auto.type == 0) return;

    if (s_auto.type == 1) {
        if (!s_auto.pressed) {
            ui_indev_sim_set(s_auto.x, s_auto.y, 1, 1);
            s_auto.pressed = true;
            s_auto.t0 = now;
        } else if (now - s_auto.t0 >= (uint32_t)s_auto.ms) {
            ui_indev_sim_set(s_auto.x, s_auto.y, 0, 1);
            s_auto.sim_release_t = now;
            s_auto.sim_release_pending = true;
            s_auto.type = 0;
            printf("DBG tap done x=%d y=%d\n", s_auto.x, s_auto.y);
        }
        return;
    }

    /* 滑动：线性插值，按帧推给 LVGL，让它自己判手势 */
    if (s_auto.t0 == 0) {
        s_auto.t0 = now;
        ui_indev_sim_set(s_auto.x, s_auto.y, 1, 1);
        return;
    }
    uint32_t el = now - s_auto.t0;
    if (el >= (uint32_t)s_auto.ms) {
        ui_indev_sim_set(s_auto.x2, s_auto.y2, 0, 1);
        s_auto.sim_release_t = now;
        s_auto.sim_release_pending = true;
        printf("DBG swipe done\n");
        s_auto.type = 0;
        return;
    }
    int k = (int)(1000 * el / (uint32_t)s_auto.ms);
    int x = s_auto.x + (s_auto.x2 - s_auto.x) * k / 1000;
    int y = s_auto.y + (s_auto.y2 - s_auto.y) * k / 1000;
    ui_indev_sim_set(x, y, 1, 1);
}

static esp_err_t dbg_post(const ui_dbg_cmd_t *c)
{
    if (!s_dbg_q) return ESP_ERR_INVALID_STATE;
    if (xQueueSend(s_dbg_q, c, 0) != pdTRUE) return ESP_ERR_TIMEOUT;
    return ESP_OK;
}

esp_err_t ui_debug_tap(int x, int y, int ms)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_TAP, .x = x, .y = y, .ms = ms };
    return dbg_post(&c);
}

esp_err_t ui_debug_hold(int x, int y, int ms)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_HOLD, .x = x, .y = y, .ms = ms };
    return dbg_post(&c);
}

esp_err_t ui_debug_tap_text(const char *text)
{
    if (!text) return ESP_ERR_INVALID_ARG;
    ui_dbg_cmd_t c = { .type = UI_DBG_TAP_TEXT };
    strncpy(c.text, text, sizeof(c.text) - 1);
    return dbg_post(&c);
}

esp_err_t ui_debug_swipe(int x1, int y1, int x2, int y2, int ms)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_SWIPE, .x = x1, .y = y1,
                       .x2 = x2, .y2 = y2, .ms = ms };
    return dbg_post(&c);
}

esp_err_t ui_debug_shot_async(int step)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_SHOT, .step = step > 0 ? step : 1 };
    return dbg_post(&c);
}

esp_err_t ui_debug_shot_hid_async(int step)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_SHOT_HID, .step = step > 0 ? step : 1 };
    return dbg_post(&c);
}

esp_err_t ui_debug_dump_hits(void)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_HITS };
    return dbg_post(&c);
}

esp_err_t ui_debug_dump_state(void)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_STATE };
    return dbg_post(&c);
}

esp_err_t ui_debug_render_probe(void)
{
    ui_dbg_cmd_t c = { .type = UI_DBG_RENDER };
    return dbg_post(&c);
}

static int count_objs(lv_obj_t *o)
{
    if (!o) return 0;
    int n = 1;
    uint32_t cnt = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cnt; i++) n += count_objs(lv_obj_get_child(o, i));
    return n;
}

static lv_obj_t *find_chart(lv_obj_t *o)
{
    if (!o) return NULL;
    if (lv_obj_check_type(o, &lv_chart_class)) return o;
    uint32_t cnt = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cnt; i++) {
        lv_obj_t *r = find_chart(lv_obj_get_child(o, i));
        if (r) return r;
    }
    return NULL;
}

/* 临时隐藏所有 label，用来量文字/字体渲染占多少。 */
static int hide_labels(lv_obj_t *o, bool hide)
{
    if (!o) return 0;
    int n = 0;
    if (lv_obj_check_type(o, &lv_label_class)) {
        if (hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
        else      lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
        n++;
    }
    uint32_t cnt = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cnt; i++) n += hide_labels(lv_obj_get_child(o, i), hide);
    return n;
}

/* 临时把所有 radius>0 的对象改成直角，量圆角 mask 的成本。 */
#define RADIUS_MAX 128
static lv_obj_t *s_r_obj[RADIUS_MAX];
static int       s_r_val[RADIUS_MAX];
static int       s_r_n;

static void clear_radius(lv_obj_t *o)
{
    if (!o) return;
    lv_coord_t r = lv_obj_get_style_radius(o, 0);
    if (r > 0 && s_r_n < RADIUS_MAX) {
        s_r_obj[s_r_n] = o;
        s_r_val[s_r_n] = (int)r;
        s_r_n++;
        lv_obj_set_style_radius(o, 0, 0);
    }
    uint32_t cnt = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < cnt; i++) clear_radius(lv_obj_get_child(o, i));
}

static void restore_radius(void)
{
    for (int i = 0; i < s_r_n; i++) {
        lv_obj_set_style_radius(s_r_obj[i], (lv_coord_t)s_r_val[i], 0);
    }
    s_r_n = 0;
}

static void render_one_page(int page, const char *name)
{
    ui_shell_probe_show(page);
    lv_obj_t *p = ui_shell_probe_obj(page);
    if (!p) {
        printf("DBG render page=%d name=%s missing\n", page, name);
        return;
    }

    lv_obj_update_layout(p);

    /* 第一次渲染预热字体/缓存，第二次计时 */
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);

    lv_obj_invalidate(lv_screen_active());
    int64_t t0 = esp_timer_get_time();
    lv_refr_now(NULL);
    int64_t t1 = esp_timer_get_time();
    int total = (int)(t1 - t0);
    int render = (int)s_last_render_us;
    if (render <= 0) render = total > 11250 ? total - 11250 : 0;

    printf("DBG render page=%d name=%s obj=%d total_us=%d render_us=%d\n",
           page, name, count_objs(p), total, render);

    /* 隐藏文字再量一次：字体渲染是软件绘制的大头之一 */
    int labels = hide_labels(p, true);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    lv_obj_invalidate(lv_screen_active());
    int64_t l0 = esp_timer_get_time();
    lv_refr_now(NULL);
    int64_t l1 = esp_timer_get_time();
    int no_text = (int)(l1 - l0);
    printf("DBG render_text labels=%d no_text_us=%d text_us=%d\n",
           labels, no_text, total > no_text ? total - no_text : 0);
    hide_labels(p, false);

    s_r_n = 0;
    clear_radius(p);
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(NULL);
    lv_obj_invalidate(lv_screen_active());
    int64_t r0 = esp_timer_get_time();
    lv_refr_now(NULL);
    int64_t r1 = esp_timer_get_time();
    int no_radius = (int)(r1 - r0);
    printf("DBG render_radius n=%d no_radius_us=%d radius_us=%d\n",
           s_r_n, no_radius, total > no_radius ? total - no_radius : 0);
    restore_radius();

    if (page == 2) {
        lv_obj_t *chart = find_chart(p);
        if (chart) {
            lv_obj_add_flag(chart, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(lv_screen_active());
            lv_refr_now(NULL);
            lv_obj_invalidate(lv_screen_active());
            int64_t c0 = esp_timer_get_time();
            lv_refr_now(NULL);
            int64_t c1 = esp_timer_get_time();
            int no_chart = (int)(c1 - c0);
            printf("DBG render_chart total_us=%d no_chart_us=%d chart_us=%d\n",
                   total, no_chart, total > no_chart ? total - no_chart : 0);
            lv_obj_remove_flag(chart, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void ui_debug_render_probe_run(void)
{
    static const char *names[] = {
        "idle", "ports", "wave", "perf", "wol", "settings"
    };
    int saved = ui_shell_cur_page();
    printf("DBG render_begin saved=%d\n", saved);

    /* 临时隐藏 system layer（perf 角标），量“纯页面”而不含角标合成 */
    lv_obj_t *sys = lv_display_get_layer_sys(lv_display_get_default());
    if (sys) lv_obj_add_flag(sys, LV_OBJ_FLAG_HIDDEN);

    /* 空白 screen 基线：只含整屏背景 + 一次 QSPI flush */
    lv_obj_t *blank = uiw_screen(NULL);
    if (blank) {
        lv_screen_load(blank);
        lv_obj_invalidate(blank);
        lv_refr_now(NULL);
        lv_obj_invalidate(blank);
        int64_t b0 = esp_timer_get_time();
        lv_refr_now(NULL);
        int64_t b1 = esp_timer_get_time();
        printf("DBG render_base total_us=%d\n", (int)(b1 - b0));
        ui_shell_reload_root();
        lv_obj_delete(blank);
    }

    for (int i = 0; i < 6; i++) render_one_page(i, names[i]);
    ui_shell_probe_show(saved);
    if (sys) lv_obj_remove_flag(sys, LV_OBJ_FLAG_HIDDEN);
    printf("DBG render_end restored=%d\n", saved);
}

/* ---------------- 任务 ---------------- */

/**
 * uiw_act(arg) → ui_do_act(act, 0) 的适配层。
 *
 * 见 ui_start 里注册处的说明：走 uiw_click/ uiw_pill_btn 的都是"无参动作"，
 * 动作号直接放在 arg 里，所以这里把 arg 当 act、参数补 0。
 * 需要真正的第 2 个参数的场合（选端口/调亮度/选省份/选城市），
 * 页面代码都是直接调 ui_do_act(ACT_xxx, n)，不经过这条路径。
 */
static void uiw_act_to_action(int arg)
{
    ui_do_act(arg, 0);
}

static void ui_loop_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "UI 任务启动（core %d）", xPortGetCoreID());

    ui_pages_init();              /* 建首页：由 ui_pages.c 提供 */

    /* 主界面已经建好，先显示 1.6s 启动动画；结束后自动切回主界面。 */
    ui_boot_start(lv_screen_active());

    for (;;) {
        uint32_t perf_loop_t0 = (uint32_t)esp_timer_get_time();
        /* 先处理跨任务投递的动作（数量少，一次最多 4 条，避免饿死渲染） */
        ui_post_t item;
        for (int i = 0; i < 4 && xQueueReceive(s_q, &item, 0) == pdTRUE; i++) {
            if (item.fn) item.fn(item.arg);
        }

        /* 自动化调试命令：先执行"意图"（截图/命中框/启动点击），
         * 再推进触摸状态机。全部在 UI 任务里，满足 LVGL 单线程约束。 */
        if (s_dbg_q) {
            ui_dbg_cmd_t c;
            for (int i = 0; i < 2 && xQueueReceive(s_dbg_q, &c, 0) == pdTRUE; i++) {
                dbg_execute(&c);
            }
        }
        dbg_autopilot_tick();

        /* 翻页拖拽轮询：必须每帧调，靠它维护按下/拖动/松开状态机。
         * 放在 lv_timer_handler 之前，这样本帧的触摸位移能立刻反映到容器偏移。 */
        /* ── 开机自动自测（调试期）─── */
#define UI_AUTO_SELFTEST 0
#if UI_AUTO_SELFTEST
        {
            static int stage = -1;
            static uint32_t t_last;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (stage < 0) { stage = 0; t_last = now_ms; }
            uint32_t el = now_ms - t_last;
            if (stage == 0 && el > 20000) {
                ESP_LOGW(TAG, "SHOT 待机页（天气应已有数据）");
                ui_debug_dump_shot(1);
                stage = 1; t_last = (uint32_t)(esp_timer_get_time() / 1000);
            } else if (stage == 1 && el > 2000) {
                ui_shell_go_page(UI_PG_SETTINGS);
                stage = 2; t_last = (uint32_t)(esp_timer_get_time() / 1000);
            } else if (stage == 2 && el > 1200) {
                ESP_LOGW(TAG, "SHOT 设置页");
                ui_debug_dump_shot(1);
                stage = 3;
            }
        }
#endif

        auto_off_tick();
        hub_link_recover_tick();
        pc_power_automation_tick();
        ui_shell_visibility_tick();
        ui_shell_poll_drag();

        uint32_t perf_lv_t0 = (uint32_t)esp_timer_get_time();
        uint32_t idle = lv_timer_handler();
        ui_perf_lv((uint32_t)esp_timer_get_time() - perf_lv_t0);

        /* ── 首帧稳定后再点亮背光 ──────────────────────────────
         * 上电花屏的原因：面板 init 完 GRAM 里是随机内容，背光一开就照出来。
         * 顺序必须是：黑屏 → 把完整一帧写进 GRAM → 点亮。
         * 这里等 3 个刷新周期（约 24ms），足够首批脏区全部送完。
         * 亮度取用户保存的偏好（ui_state_bright_pct）。 */
        {
            static int boot_frames;
            if (boot_frames >= 0) {
                if (++boot_frames > 3) {
                    bsp_display_set_brightness((uint8_t)ui_state_bright_pct());
                    ESP_LOGI(TAG, "首帧已稳定，点亮背光（%d%%）", ui_state_bright_pct());
                    boot_frames = -1;
                }
            }
        }

        /* 状态栏刷新：时间/功率/链路状态需要定期更新。
         * 之前 ui_shell_refresh_header() **从未被调用**，所以状态栏永远停在
         * 建界面时那一刻的初值（时间不走、功率不变），看起来像"状态栏没常驻"。
         * 1s 足够（只显示到分钟），而且函数内部会比较内容，
         * 真没变化时不会重建，不产生闪烁。
         * 原来 200ms 会让静态页 4~15 次/秒整屏重绘；1s 能把静态刷新次数
         * 压到 1~2 次/秒，代价是功率/链路状态最多晚 1 秒更新。 */
        {
            static uint32_t last_hdr_ms;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (now_ms - last_hdr_ms >= 1000) {
                last_hdr_ms = now_ms;
                ui_shell_refresh_header();
            }
        }

        /* 其他页面5Hz业务tick（波形页改为每主循环轮询gen，见下）。 */
        {
            static uint32_t last_wave_ms;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (now_ms - last_wave_ms >= 200) {
                last_wave_ms = now_ms;
                if (!ui_shell_in_sub()) {
        ui_ota_status_tick();
                    if (ui_shell_cur_page() == UI_PG_PORTS) ui_page_ports_tick();
                    else if (ui_shell_cur_page() == UI_PG_WOL) ui_page_wol_tick();
        else if (ui_shell_cur_page() == UI_PG_DEEPSEEK) ui_page_deepseek_tick();
        else if (ui_shell_cur_page() == UI_PG_CALENDAR) ui_page_calendar_tick();
        else if (ui_shell_cur_page() == UI_PG_WHALE) ui_page_whale_tick();
        else if (ui_shell_cur_page() == UI_PG_MUSIC) ui_page_music_tick();
        else if (ui_shell_cur_page() == UI_PG_SPECTRUM) ui_page_spectrum_tick();
                } else if (ui_shell_sub_is(ui_page_build_portstate)) {
                    ui_page_portstate_tick();
                }
            }
        }

        /* 波形页：每主循环轮询历史generation（未变化直接return，代价极小）。
         * 以前和200ms业务tick共用节拍，两者相位漂移时会漏掉一个历史样本；
         * chart动画已在200ms内结束却迟迟没有新样本，表现为平移一段后突然
         * 冻结约200ms再恢复。改成随历史到达立刻启动插值，动画时长也按实际
         * 采样间隔自适应，消除这种相位导致的周期性停顿。 */
        if (!ui_shell_in_sub() && ui_shell_cur_page() == UI_PG_WAVE) {
            ui_page_wave_tick();
        }

        /* 性能页：上位机 metrics.seq 变化时重建指标卡（1s 检查一次）。 */
        {
            static uint32_t last_perf_ms;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (now_ms - last_perf_ms >= 1000) {
                last_perf_ms = now_ms;
                if (ui_shell_cur_page() == UI_PG_PERF && !ui_shell_in_sub())
                    ui_page_perf_tick();
            }
        }

        /* 波形 chart 单独 30fps 位置插值；数据本身仍按 5Hz */
        {
            static uint32_t last_wave_frame_ms;
            uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (now_ms - last_wave_frame_ms >= 33) {
                last_wave_frame_ms = now_ms;
                if (ui_shell_cur_page() == UI_PG_WAVE && !ui_shell_in_sub())
                    ui_page_wave_frame_tick();
            }
        }

        /* 每秒打一次渲染健康度：flush 计数若长期不涨，说明 LVGL 没在刷屏。
         * 只在计数变化时打，避免无谓日志。 */
        {
            static uint32_t last_cnt;
            static uint32_t last_tick;
            uint32_t now = (uint32_t)(esp_timer_get_time() / 1000000);
            if (s_flush_cnt != last_cnt && now != last_tick) {
                ESP_LOGI(TAG, "渲染运行中：flush 累计 %u 帧（过去 1 秒新增 %u）",
                         (unsigned)s_flush_cnt, (unsigned)(s_flush_cnt - last_cnt));
                last_cnt = s_flush_cnt;
                last_tick = now;
            }
        }

        /* ⚠ 上限必须压到 8ms 而不是 20ms。
         *
         * 为什么：lv_timer_handler 的返回值只是"建议等多久"，而**触摸采样
         * 只发生在它被调用的那一瞬间**。等 20ms 意味着触摸只有 50Hz，
         * 手指快速滑动时整段轨迹只被采到 2~3 个点，位移达不到 LVGL 的
         * SCROLL_LIMIT(10px) 判定，就被当成"点击"而不是"滚动" ——
         * 表现正是「列表拖不动，只能点」。8ms 对应 ≥125Hz，够 LVGL 判出手势。
         *
         * 无触摸时不必这么勤：用 bsp_touch_ready() 之外还得看有没有按下，
         * 但那要额外读一次 I2C。这里折中：始终 8ms，渲染没活时 CPU 占用很低
         * （lv_timer_handler 空转微秒级），换来稳定的触摸响应。
         */
        /* 输入读定时器已经是8ms；主循环最多睡4ms，保证新触摸采样与
         * poll_drag 能及时处理（而不是一帧拖两帧）。 */
        if (idle == LV_NO_TIMER_READY || idle > 4) idle = 4;
        vTaskDelay(pdMS_TO_TICKS(idle ? idle : 1));
        ui_perf_loop((uint32_t)esp_timer_get_time() - perf_loop_t0);
    }
}

/**
 * 把当前整屏以可解析的文本打到 console（UART0）。
 *
 * 格式：SHOTB <w> <h> 然后每行一串 hex（每像素 4 字符，RGB565），最后 SHOTE。
 * 上位机 tools/shot.py 负责还原成图。
 * step 是采样步长：2 表示隔一个像素取一个（数据量减到 1/4，够看布局）。
 */
void ui_debug_dump_shot(int step)
{
    if (!s_fb) return;
    if (step < 1) step = 1;

    /* 截图期间让 console 独占：ESP_LOG 停掉、主循环的周期 printf 也停掉
     * （main.c 会查 ui_debug_busy）。否则日志字节会插进 SHOTB..SHOTE 中间，
     * PC 端解析出的图缺行。留 60ms 给在途日志收尾。 */
    s_dumping = true;
    esp_log_level_t old_level = esp_log_level_get("*");
    esp_log_level_set("*", ESP_LOG_ERROR);
    vTaskDelay(pdMS_TO_TICKS(60));

    /* ⚠ 必须先强制重绘一遍再读 buffer。
     * DIRECT 模式只保证"渲染过的内容正确"，而 lv_obj_set_x()/标签改文字
     * 这些都只是**标脏**，真正的绘制发生在 lv_timer_handler 里。
     * 直接读 buffer 会拿到上一帧的旧画面 ——
     * 实测踩过：页码已经跳到第 6 页，导出的图却还是待机页。 */
    lv_display_t *disp = lv_display_get_default();
    if (disp) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(disp);
    }

    int w = UI_H_RES, h = UI_V_RES;
    int ow = w / step, oh = h / step;

    printf("SHOTB %d %d\n", ow, oh);
    /* 一行最多 ow 个像素 × 4 字符 + 换行 + 结尾 0。
     * 之前写成 64*8+8 = 520，而 140 像素行需要 561 字节 —— 行被截断，
     * 导出的图右侧缺一块（表现为"图只有 516 字符宽"，看着像画面缺内容）。 */
    static char lb[2600];   /* 全分辨率一行需 560×4+2 字节，1024 会截断 */
    for (int y = 0; y < oh; y++) {
        int n = 0;
        for (int x = 0; x < ow; x++) {
            uint16_t v = s_fb[(y * step) * w + (x * step)];
            n += snprintf(lb + n, sizeof(lb) - n, "%04X", v);
            if (n > (int)sizeof(lb) - 8) break;
        }
        lb[n++] = '\n';
        lb[n] = 0;
        printf("%s", lb);
    }
    printf("SHOTE\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(30));
    esp_log_level_set("*", old_level);
    s_dumping = false;
}

/**
 * 与 ui_debug_dump_shot 同一块整屏缓冲，但把像素按 NDJSON 小包发给
 * USB HID hostlink。0.9.7+ 默认 HID-only，没有 COM3；这条路不依赖 UART，
 * 让真机截图回归也能在 HID 上跑。每个包都小于 HOSTLINK_LINE_MAX。
 */
void ui_debug_dump_shot_hid(int step)
{
    if (!s_fb) return;
    if (step < 1) step = 1;

    lv_display_t *disp = lv_display_get_default();
    if (disp) {
        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(disp);
    }

    int w = UI_H_RES, h = UI_V_RES;
    int ow = w / step, oh = h / step;
    char line[256];
    snprintf(line, sizeof(line),
             "{\"t\":\"shot_hid\",\"ev\":\"begin\",\"w\":%d,\"h\":%d,\"step\":%d}",
             ow, oh, step);
    hostlink_send(line);

    static const char hexdig[] = "0123456789ABCDEF";
    static char hex[1201];      /* 300 px * 4 chars */
    static char frame[HOSTLINK_LINE_MAX];
    const int chunk_px = 300;

    for (int y = 0; y < oh; y++) {
        for (int x0 = 0; x0 < ow; x0 += chunk_px) {
            int n = ow - x0;
            if (n > chunk_px) n = chunk_px;
            for (int i = 0; i < n; i++) {
                uint16_t v = s_fb[(y * step) * w + (x0 + i) * step];
                hex[i * 4 + 0] = hexdig[(v >> 12) & 0x0F];
                hex[i * 4 + 1] = hexdig[(v >> 8) & 0x0F];
                hex[i * 4 + 2] = hexdig[(v >> 4) & 0x0F];
                hex[i * 4 + 3] = hexdig[v & 0x0F];
            }
            hex[n * 4] = '\0';
            int len = snprintf(frame, sizeof(frame),
                               "{\"t\":\"shot_hid\",\"ev\":\"data\",\"row\":%d,\"x\":%d,\"n\":%d,\"hex\":\"%s\"}",
                               y, x0, n, hex);
            if (len > 0 && len < (int)sizeof(frame)) hostlink_send(frame);
            if ((x0 / chunk_px) & 1) vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
    hostlink_send("{\"t\":\"shot_hid\",\"ev\":\"end\"}");
}

bool ui_debug_get_fb(const uint16_t **buf, int *w, int *h)
{
    if (!s_fb) return false;
    if (buf) *buf = s_fb;
    if (w) *w = UI_H_RES;
    if (h) *h = UI_V_RES;
    return true;
}

esp_err_t ui_start(void)
{
    if (s_running) return ESP_OK;

    /* 自动化调试队列：主机侧通过 hostlink 的 dbg 命令投递，
     * 由 UI 任务执行。放在这里创建，保证 ui_start 之后才可用。 */
    if (!s_dbg_q) {
        s_dbg_q = xQueueCreate(8, sizeof(ui_dbg_cmd_t));
        if (!s_dbg_q) return ESP_ERR_NO_MEM;
    }

    /* 显示未启用时（sdkconfig 里 BSP_ENABLE_DISPLAY=n）如实返回，
     * 让调用方按"无屏版本"继续跑，不要崩机 */
    if (!bsp_display_ready()) {
        ESP_LOGW(TAG, "显示屏未初始化（CONFIG_BSP_ENABLE_DISPLAY 未开启？），跳过 UI");
        return ESP_ERR_NOT_SUPPORTED;
    }

    /* 界面偏好要在建页之前载入：亮度必须首帧就生效，
     * 否则用户会看到"先亮一下再变暗"。
     * 未初始化 NVS 时 ui_state_load 会打日志并保持默认值，不阻断。 */
    ui_state_load();

    lv_init();
    lv_tick_set_cb(tick_cb);

    /* ⚠ **必须在这里注册动作回调，否则所有按钮都是死的。**
     *
     * 这是踩过的最隐蔽的一个 bug：
     *   uiw_pill_btn() / uiw_click() 内部会把动作号存进 LVGL 的 user_data，
     *   点击时走 uiw_act(arg) → s_act_cb(arg)。
     *   而 s_act_cb 只在 uiw_set_act_cb() 里赋值 —— 整个工程**从没调用过它**，
     *   于是 s_act_cb 永远是 NULL，uiw_act() 什么都不做也不报错。
     *
     * 后果：WiFi 页的「打开热点/忘记网络」、检查更新、天气定位、
     *   波形页模式切换…… 所有用 uiw_click 绑定的按钮全部"点了没反应"，
     *   但日志一片安静，非常难查。
     *
     * 适配层说明：
     *   uiw_act 的签名只带一个 arg（就是 ACT_ 枚举值），
     *   而 ui_do_act(act, arg) 需要两个参数。
     *   走 uiw_click 的都是无参动作，所以补 0；
     *   需要参数的（选端口、调亮度、选省份…）本来就直接调 ui_do_act，
     *   不经这条路径。 */
    uiw_set_act_cb(uiw_act_to_action);

    s_disp = lv_display_create(UI_H_RES, UI_V_RES);
    if (!s_disp) return ESP_ERR_NO_MEM;

    /* ── 绘图缓冲：**整屏**，放 PSRAM ────────────────────────────
     *
     * 为什么必须是整屏（而不是原来的 40 行 partial）：
     *   demo 板的 AXS15231B 在 QSPI 模式下**只能顺序写 GRAM，不支持定位行**
     *   （组件在 QSPI 分支跳过 RASET，非零行用 RAMWRC"从上次位置继续"）。
     *   partial 模式下脏区是跳跃的 → 数据写到错误行 → 静止时脏东西逐帧累积。
     *   整屏模式每次从 y=0 顺序写完整个屏，天然匹配这个限制。
     *   （这条结论是实测出来的：手工补发 RASET 会导致整屏上移、只剩顶部可见。）
     *
     * 为什么放 PSRAM：
     *   560×170×2 = 190,400 字节。内部 RAM 空闲只有 162KB，不够。
     *   IDF 6.0 的 SPI 驱动支持 PSRAM 作为发送缓冲
     *   （spi_master.c 里有 esp_ptr_dma_ext_capable 分支，ESP32-S3 的
     *    SPI 可 DMA 直接读 PSRAM），所以 MALLOC_CAP_SPIRAM 是可行的。
     *
     * 代价：
     *   · 每帧都要重绘整屏（LVGL 的 FULL 模式没有脏区优化）
     *   · QSPI 40MHz 下 190KB 约 4.8ms，仍在 8ms 节拍内
     *   · 但内容不变时不会有帧（LVGL 只在 invalidate 时才渲染）
     *
     * 如果 PSRAM 分配失败，退回 partial 模式并打错误日志 ——
     * 那种情况屏会脏，但至少能显示，不至于全黑。
     */
    /* ── 绘图缓冲：FULL（整屏）────────────────────────────────────
     *
     * ⚠ **这是唯一可行的模式，不要再改回 partial**（已两次实测确认）：
     *   QSPI 模式下 AXS15231B 的 RASET（0x2B 行定位）无效，
     *   面板只按内部指针顺序递增写 GRAM。
     *   partial 的脏区是**跳跃**的（例：只刷 y=100..120），
     *   面板无法定位到 y=100，数据被写到错误行 → 静止时脏东西累积、
     *   或画面抬高/重复/只剩一部分。
     *   两次尝试 partial 都是这个结果（一次在格式错位时、一次在格式修正后），
     *   说明与像素格式无关，是 QSPI 模式的硬限制。
     *
     * ⚡ 用 **DIRECT** 模式而不是 FULL —— 这是关键优化：
     *   · FULL：每帧把整屏所有对象重绘一遍（实测滑动时 40~90ms/帧）
     *   · DIRECT：buffer 同样是整屏，但 LVGL **只重绘脏区**，其余像素原样保留
     *   两者 flush 时都传整屏（QSPI 顺序写的要求），传输成本相同，
     *   但 DIRECT 的渲染量只有脏区那么大 → 滑动帧率大幅提升。
     *   DIRECT 要求 buffer 必须是整屏（我们本来就是）。
     *
     * 缓冲区放 PSRAM：
     *   560×170×2 = 190400 B，内部 RAM 只有 162KB 空闲，装不下。
     *   注意发送时**不能**直接把这块 PSRAM 交给 SPI（会 priv TX buffer 失败），
     *   所以 bsp_display_draw_bitmap 里会分 40 行小块拷到内部 RAM 再发。
     */
    size_t full_sz = UI_H_RES * UI_V_RES * sizeof(uint16_t);
    void  *buf_a = heap_caps_malloc(full_sz, MALLOC_CAP_SPIRAM);
    void  *buf_b = heap_caps_malloc(full_sz, MALLOC_CAP_SPIRAM);
    bool   async_ready = false;

    if (buf_a && buf_b) {
        s_flush_q = xQueueCreate(4, sizeof(ui_flush_job_t));
        if (s_flush_q) {
            TaskHandle_t fh = NULL;
            if (xTaskCreatePinnedToCore(ui_flush_worker, "ui_flush", 6144, NULL,
                                        4, &fh, 0) == pdPASS) {
                async_ready = true;
            } else {
                vQueueDelete(s_flush_q);
                s_flush_q = NULL;
            }
        }
    }

    if (async_ready) {
        /* 双整屏：UI 渲染下一帧的同时，worker 把上一帧通过 QSPI 发出。 */
        lv_display_set_buffers(s_disp, buf_a, buf_b, full_sz,
                               LV_DISPLAY_RENDER_MODE_DIRECT);
        s_fb = (uint16_t *)buf_a;
        s_flush_async = true;
        ESP_LOGI(TAG, "绘图缓冲：双整屏 %u×2 字节（PSRAM，异步 flush）",
                 (unsigned)full_sz);
    } else {
        /* 只拿到一块（或队列/任务创建失败）时退回单缓冲同步刷。 */
        if (!buf_a && buf_b) { buf_a = buf_b; buf_b = NULL; }
        if (buf_b) { heap_caps_free(buf_b); buf_b = NULL; }
        if (!buf_a) {
            ESP_LOGE(TAG, "PSRAM 整屏缓冲申请失败");
            lv_display_delete(s_disp);
            s_disp = NULL;
            return ESP_ERR_NO_MEM;
        }
        lv_display_set_buffers(s_disp, buf_a, NULL, full_sz,
                               LV_DISPLAY_RENDER_MODE_DIRECT);
        s_fb = (uint16_t *)buf_a;
        s_flush_async = false;
        ESP_LOGW(TAG, "绘图缓冲：单整屏（异步双缓冲未就绪，回退同步）");
    }
    lv_display_set_flush_cb(s_disp, flush_cb);
    /* 默认16ms刷新节拍（62.5Hz上限）；把显示刷新定时器提到8ms，高刷新
     * 动画（呼吸/拖动吸附）可以在传输允许时跑到125Hz计时粒度。 */
    {
        lv_timer_t *refr = lv_display_get_refr_timer(s_disp);
        if (refr) lv_timer_set_period(refr, 8);
    }
    /* 帧时间统计：验证 PSRAM 对象树是否拖慢渲染（见 frame_stat_cb 注释）。
     * 只在调试期有用，但开销极小（两次 esp_timer_get_time），保留无妨。 */
    lv_display_add_event_cb(s_disp, frame_stat_cb, LV_EVENT_RENDER_START, NULL);
    lv_display_add_event_cb(s_disp, frame_stat_cb, LV_EVENT_RENDER_READY, NULL);

    s_q = xQueueCreate(8, sizeof(ui_post_t));
    if (!s_q) return ESP_ERR_NO_MEM;

    /* 触摸：bsp_touch 只管读点，注册 indev 是这一层的事 */
    if (bsp_touch_ready()) {
        if (ui_indev_register() != ESP_OK) {
            ESP_LOGW(TAG, "触摸注册失败：界面只能看不能点");
        }
    } else {
        ESP_LOGW(TAG, "触摸未就绪（CONFIG_BSP_ENABLE_TOUCH 未开启？）：界面只读");
    }

    /* 绑 core 1（见文件头 ③）。栈 8 KB：LVGL 的对象树递归与 draw 回调都比较吃栈，
     * 4 KB 在页面复杂时会溢出（实测切到波形页后踩栈）。 */
    if (xTaskCreatePinnedToCore(ui_loop_task, "ui_loop", 8192, NULL, 4, &s_task, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }

    s_running = true;
    ESP_LOGI(TAG, "UI 已启动：%dx%d DIRECT（脏区渲染 + 整屏发送）", UI_H_RES, UI_V_RES);

    /* 打一份内存分布：确认帧缓冲确实落在内部 RAM、PSRAM 有余量。
     * 这行日志在上板首启时很有用 —— 如果 "内部 RAM 空闲" 低于 40 KB，
     * 说明该考虑把更多东西挪到 PSRAM 了。 */
    ui_lv_mem_dump();
    return ESP_OK;
}

bool ui_is_running(void)
{
    return s_running;
}

/* ---------------- 跨任务投递 ---------------- */

esp_err_t ui_post(void (*fn)(void *arg), void *arg)
{
    if (!s_q || !fn) return ESP_ERR_INVALID_STATE;
    ui_post_t item = { .fn = fn, .arg = arg };
    /* 0 超时：UI 忙时直接丢弃，调用方自己决定要不要重试。
     * 绝不阻塞投递方 —— 否则 UI 一慢就会把采集/网络任务一起拖死。 */
    return xQueueSend(s_q, &item, 0) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT;
}
