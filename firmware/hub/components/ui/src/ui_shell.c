/**
 * @file ui_shell.c
 * @brief 6 页翻页容器 + 常驻状态栏 + 子页导航
 *
 * ── 为什么整页容器平移，而不是换 screen ────────────────────────
 * 6 页全部建在同一个宽容器里（宽 6×560），滑动只是改容器的 x 偏移。
 * 优点：手指拖动时是真正的"跟手"，页面之间没有重建、没有闪烁。
 * 代价：6 页对象树全常驻约 46KB —— 已通过自定义分配器挪到 PSRAM，
 *      内部 RAM 只承担帧缓冲，所以这个代价可以接受。
 *
 * ── 触摸拖动：必须自己记账绝对坐标 ──────────────────────────
 * 不能用 LV_EVENT_PRESSING 的 event param 取 indev：
 *   LVGL 9 里 PRESSED/RELEASED 走 lv_indev_send_event()，参数是 indev；
 *   而 PRESSING 走 lv_obj_send_event()，参数是"被按的对象"。
 *   于是 lv_event_get_indev() / lv_indev_get_vect() 读到的是垃圾位移，
 *   表现就是"完全拖不动"。这是模拟器上实测踩过的坑。
 *
 * 正确做法：在 g_root 上监听 PRESSED / PRESSING / RELEASED，
 * 每次都调 lv_indev_get_point() 取**绝对坐标**，位移由我们自己相减。
 *
 * ── 为什么不能用 lv_indev_get_point 的结果直接 clamp ────────
 * 手指拖出屏幕边缘后坐标会被 clamp 在边上，快速甩页会"卡住"。
 * 这里仍然用它的值（固件没有 Win32 那种越界坐标可取），
 * 但位移记在 s_drag_dx 里，clamp 只影响单帧取值、不影响累计判断 ——
 * 甩页靠的是松手时的 dx，dx 在越界前已经累计够了。
 */

#include "ui_shell.h"
#include "ui_state.h"
#include "ui_widgets.h"
#include "ui_pages.h"
#include "ui_core.h"
#include "ui_indev.h"

#include "bsp_board.h"
#include "bsp_display.h"
#include "netwifi.h"
#include "hostlink.h"
#include "ota.h"
#include "bsp_pins.h"
#include "timesync.h"
#include "lvgl.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

static const char *TAG = "shell";

/* 超过该位移视为"拖动"。
 *
 * ⚠ 原来是 10px —— 在 560×170 的小屏上，手指点一下的抖动就能超过 10px，
 * 于是每次点击都被判成"拖动"，松手后 s_suppress_click 被置位，
 * 紧接着的 CLICKED 被 ui_do_act 吞掉 → 表现为"按钮点不了"。
 * 提到 25px：正常点击抖不动这么多，真实拖动又轻松超过。 */
#define CLICK_SLOP  32
/* 按下后小范围手指抖动不移动页面；超过该门限才进入真正拖动/翻页。
 * 连续快速点击同一位置时不会因为几像素 jitter 就反复平移+回弹，也不再误吞点击。 */
#define DRAG_START_SLOP  8
#define SNAP_DEBUG_SHOW 0
/* 吸附动画时长 */
#define SNAP_MS     180
/* 子页切换不再做整页淡入：全屏 alpha layer 在 PSRAM 上非常贵，
 * 是子页打开/返回时掉帧的主要来源之一。直接瞬时切换，零半透明合成。 */

/* ---------------- 全局结构 ---------------- */

static lv_obj_t *g_root;        /* 独立 screen */
static lv_obj_t *g_header;      /* 常驻状态栏层 */
static lv_obj_t *g_pages;       /* 6 页大容器 */
static lv_obj_t *g_dots;        /* 页码点层 */
static lv_obj_t *g_alert_hit;   /* 状态栏异常角标热区 */
static lv_obj_t *g_page_obj[UI_SHELL_PAGES];

/* 页面滑动快照：滑动时隐藏实时对象树，移动 6 张预渲染图。
 * 这样 180ms 吸附动画不再重排文字/卡片/图表，只做图片 blit。 */
#if LV_USE_SNAPSHOT
static lv_obj_t *g_snap;
static lv_obj_t *g_snap_img[UI_SHELL_PAGES];
static lv_draw_buf_t *g_snap_buf[UI_SHELL_PAGES];
static bool s_snap_on;
static bool s_snap_ready;
static uint32_t s_snap_nz[UI_SHELL_PAGES];
#endif

static int  s_cur_off;          /* g_pages 当前 x 偏移（按可见页序号，0 .. 4/5 * 560） */
static int  s_page;             /* 当前物理页（吸附后；WOL 隐藏时不会停在这里） */

/* 页面可见性：
 *   · 上位机可在设置页勾选需要显示的主页面（uicfg/pages 位图）；
 *   · WOL 页平时只在主机离线时显示；若打开“允许 HUB 远程关机”，
 *     电脑在线时也保留，方便长按同一按钮发送关机指令。 */
static uint32_t s_vis_sig;

static bool shell_wol_visible(void)
{
    return ui_state()->remote_shutdown || !hostlink_is_online();
}

static bool shell_page_visible(int page)
{
    if (page < 0 || page >= UI_SHELL_PAGES) return false;
    if (!(ui_state()->page_mask & UI_PAGE_BIT(page))) return false;
    if (page == UI_PG_WOL) return shell_wol_visible();
    return true;
}

static int shell_visible_pages(void)
{
    int n = 0;
    for (int i = 0; i < UI_SHELL_PAGES; i++) if (shell_page_visible(i)) n++;
    return n > 0 ? n : 1;
}

static int shell_order_pos(int page)
{
    for (int i = 0; i < UI_SHELL_PAGES; i++)
        if (ui_state()->page_order[i] == page) return i;
    return page;
}

static int shell_page_ordinal(int page)
{
    if (!shell_page_visible(page)) return -1;
    int pos = shell_order_pos(page);
    int ord = 0;
    for (int i = 0; i < pos; i++)
        if (shell_page_visible(ui_state()->page_order[i])) ord++;
    return ord;
}

static int shell_page_at(int ordinal)
{
    int ord = 0;
    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        int p = ui_state()->page_order[i];
        if (!shell_page_visible(p)) continue;
        if (ord == ordinal) return p;
        ord++;
    }
    return UI_PG_IDLE;
}

static int shell_page_offset(int page)
{
    int ord = shell_page_ordinal(page);
    return (ord < 0 ? shell_visible_pages() : ord) * UIW_W;
}

static void shell_relayout_pages(void)
{
    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        int x = shell_page_offset(i);
        /* 隐藏页统一挪到所有可见页之外更远的位置：边缘橡皮筋会短暂露出
         * 最后一页右侧约150px，若隐藏页还停在 visible_pages*W 就会泄露出
         * 隐藏的音乐/频谱页快照；外移后只露出干净的背景。 */
        if (!shell_page_visible(i)) x = (shell_visible_pages() + 2) * UIW_W;
        if (g_page_obj[i]) lv_obj_set_pos(g_page_obj[i], x, 0);
#if LV_USE_SNAPSHOT
        if (g_snap_img[i]) lv_obj_set_pos(g_snap_img[i], x, 0);
#endif
    }
}

static void snap_end(void);
static void snap_refresh(int page);

/* 子页 */
static lv_obj_t *s_sub;
static ui_page_builder_t s_sub_builder;
static ui_page_builder_t s_sub_parent;   /* 返回目标；NULL = 回主页面 */

/* 拖动状态 */
static int s_down_prev;
static int s_dragging;
static int s_drag_x0;           /* 按下瞬间的 x */
static int s_drag_base;         /* 按下瞬间的容器偏移 */
static int s_drag_dx;           /* 累计位移 */
static int s_drag_dy;           /* 累计竖直位移（判断"想滚动"） */
static int s_poll_x0;           /* 按下瞬间的 x */
static int s_poll_y0;           /* 按下瞬间的 y */
static int s_suppress_click;    /* 拖动后吞掉一次点击 */
static uint32_t s_snap_guard_ms;
#define SNAP_GUARD_MS  (SNAP_MS + 40)

/* 本次触摸是否要整段忽略（含松手）。
 *
 * ⚠ guard 单独用是不够的 —— 踩过的坑：
 *   吸附动画期间来了"按下"，只 `return` 而不改状态的话，
 *   紧接着的"松手"会走进正常翻页分支，用 dx=0 算出 target=起始页，
 *   把刚翻过去的页面**又拉回来**。
 *   实测日志：go_page -> 2 ... 106ms 后 ... go_page -> 1。
 *   表现就是"点了端口卡片，翻页动画刚起又被吸回端口页"。
 * 所以 guard 命中时把整次触摸标记为忽略，直到手指抬起才清除。 */
static int s_ignore_touch;
static uint32_t s_suppress_until_ms;   /* 唤醒触摸的点击抑制有效期 */

/* 状态栏缓存：只在内容真变化时重建，拖动时每帧重建会闪烁 + 掉帧 */
static char s_hdr_time[8] = "--:--";
static char s_hdr_date[16] = "--/--";
static char s_hdr_link[16] = "USB";
static char s_hdr_pwr[12]  = "--";
static int  s_hdr_alert = -1;
static lv_obj_t *g_pwr_label;     /* 状态栏功率 label，原地改文本避免整栏闪烁 */
static int  s_hdr_idle  = -1;     /* 0=完整 1=待机精简 */
static int  s_hdr_wl    = -1;     /* 上次 WiFi 格数 */

/* ---------------- 前向声明 ---------------- */
static void page_anim_cb(void *var, int32_t v);
static void shell_header(int idle_only);
static void shell_dots(int page);
static void go_page(int page);
static void go_page_ex(int page, float release_vx);
static void back_hit_cb(lv_event_t *e);
static void header_alert_cb(lv_event_t *e);
static void on_released_evt(lv_event_t *e);

/* ---------------- 状态栏内容 ---------------- */

/**
 * 汇总状态栏需要的四段文字。
 *
 * 数据来源（全部是真实接口，没有假数据）：
 *   · 时间/日期  → timesync（未校时时显示占位）
 *   · 连线徽标   → CH637 上行链路状态 + 速率
 *   · 功率       → bsp_board_state()->total_w（6 口设备合计）
 *   · 异常提示   → anomaly_mask 是否有位
 */
static void gather_header_text(char *tbuf, size_t tcap, char *dbuf, size_t dcap,
                               char *lbuf, size_t lcap, char *pbuf, size_t pcap,
                               int *alert, int *wlevel)
{
    /* 时间：timesync 未同步时显示 --:--，不要显示假的 00:00 */
    struct tm tm_now;
    /* 编译期兜底只用于 TLS/OTA 证书校验，**不能显示在 UI 上**：
     * 用户会把它当成真实时间。UI 只认 SNTP 真正同步过的时刻。 */
    if (timesync_synced() && timesync_now(&tm_now) == ESP_OK) {
        snprintf(tbuf, tcap, "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        snprintf(dbuf, dcap, "%d/%d", tm_now.tm_mon + 1, tm_now.tm_mday);
    } else {
        snprintf(tbuf, tcap, "--:--");
        snprintf(dbuf, dcap, "--/--");
    }

    const bsp_state_t *st = bsp_board_state();

    /* 连线徽标。**demo 板必须显示「演示」**：
     * demo 板没有 INA3221/CH637，屏上的电流、功率、端口状态全是生成的。
     * 如果这里照常写 "USB 5G"，看屏的人会以为真测到了 —— 那是错的。
     * 常驻标识放在这个位置最合适：不遮挡内容、常驻、够显眼。 */
#if BSP_BOARD == BSP_BOARD_OSPTEK
    snprintf(lbuf, lcap, "演示数据");
#else
    /* 真实板：显示上行口的实际速率。四档按 CH637 手册语义：
     * 5G / 480M / 12M / 1.5M；都不连写「未连接」。 */
    switch (st->hub.upstream_speed) {
        case HUB_SPD_SS: snprintf(lbuf, lcap, "USB 5G");   break;
        case HUB_SPD_HS: snprintf(lbuf, lcap, "USB 480M"); break;
        case HUB_SPD_FS: snprintf(lbuf, lcap, "USB 12M");  break;
        case HUB_SPD_LS: snprintf(lbuf, lcap, "USB 1.5M"); break;
        default:         snprintf(lbuf, lcap, "未连接");   break;
    }
#endif

    /* 功率：V1.7 定义 total_w == port_w（6 口设备合计，不含系统自耗） */
    snprintf(pbuf, pcap, "%.1fW", (double)st->total_w);

    *alert  = (st->anomaly_mask || st->ovc_mask) ? 1 : 0;

    /* WiFi 格数：已连 + 有 IP 才给格数，否则 0 */
    *wlevel = netwifi_level();
}

/* ---------------- 状态栏层 ---------------- */

static void shell_header(int idle_only)
{
    if (!g_header) return;
    lv_obj_clean(g_header);

    if (idle_only) {
        /* 待机页：只留 WiFi 图标 + 功率（用户明确要求保留功率），不加背景。
         * 只有自定义壁纸的「浅色主题」把功率改成黑色字（浅色壁纸）；
         * 「深色主题」用白字，经典/数码管页仍保持黑底白字。 */
        const bool custom_wall = (ui_state()->idle_style == 2);
        const bool black_power = custom_wall && (ui_state()->wall_theme == 0);
        int wl = netwifi_level();
        uiw_wifi(g_header, 496, 3, wl, C_GREEN, 0x3C424B, 12);

        const bsp_state_t *st = bsp_board_state();
        char pbuf[12];
        snprintf(pbuf, sizeof(pbuf), "%.1fW", (double)st->total_w);
        g_pwr_label = uiw_text_r(g_header, pbuf, 12, 2, &fontb_12,
                                 black_power ? 0x12161D : C_T1);
        /* 过流保护必须在所有页面可见：待机页也把胶囊放在 WiFi 左侧。 */
        if (bsp_board_state()->ovc_mask) {
            uiw_ovc_badge(g_header);
            if (g_alert_hit) lv_obj_remove_flag(g_alert_hit, LV_OBJ_FLAG_HIDDEN);
        } else if (g_alert_hit) {
            lv_obj_add_flag(g_alert_hit, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    char t[8], d[16], l[16], p[12];
    int alert = 0, wl = 0;
    gather_header_text(t, sizeof(t), d, sizeof(d), l, sizeof(l), p, sizeof(p),
                       &alert, &wl);

    /* badge_state：0 绿(已连) / 1 琥珀(未连接或降速) / 2 灰(未配网) */
    int badge = 2;
#if BSP_BOARD == BSP_BOARD_OSPTEK
    /* demo 板固定用琥珀色：琥珀本身就是"注意/非正常"的语义，
     * 比绿色更合适表达"这屏的数据是生成的"。 */
    badge = 1;
#else
    if (netwifi_is_ready() && wl) badge = 0;
    else if (wl == 0)             badge = 1;
#endif

    int ovc = bsp_board_state()->ovc_mask ? 1 : 0;
    g_pwr_label = uiw_status_bar(g_header, t, d, l, badge, p, alert, wl, ovc);

    /* 只有真的显示异常角标时才允许点；无异常时也不留隐形热区。 */
    if (g_alert_hit) {
        if (alert) lv_obj_remove_flag(g_alert_hit, LV_OBJ_FLAG_HIDDEN);
        else       lv_obj_add_flag(g_alert_hit, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_shell_refresh_header(void)
{
    /* 待机页大时钟与状态栏用同一个时间源、同一节拍刷新，
     * 否则会出现"状态栏 21:08 / 大钟 21:07"（见 ui_page_idle_tick 注释）。 */
    ui_page_idle_tick();

    /* ── WiFi 状态变化：清 prov_on + 刷新 WiFi 页 ──────────────
     *
     * 两个真实问题：
     *   ① WiFi 页的状态是 builder 里一次性读的 netwifi_is_ready()，
     *      页面建好后网络才连上 → 屏上永远显示"未连接"。
     *   ② st->prov_on 只在点"打开热点"时置 1，**从没被清零**，
     *      于是配网成功后按钮还写着"配对中 · 点此查看配对码"。
     * 这里检测 ready 的上升沿：清 prov_on，并把正在看的 WiFi 页
     * 换回正常形态（配网页则退回 WiFi 主页）。 */
    {
        static int s_last_wifi = -1;
        int ready = netwifi_is_ready() ? 1 : 0;
        if (ready != s_last_wifi) {
            s_last_wifi = ready;
            if (ready) {
                ui_state_t *ust = ui_state();
                if (ust->prov_on) {
                    ust->prov_on = 0;
                    ESP_LOGI(TAG, "WiFi 已连上，清除配网态");
                }
                if (ui_shell_sub_is(ui_page_build_wifi_prov)) {
                    /* 配网成功：从配对码页退回 WiFi 页，显示"已连接" */
                    ui_shell_open_sub_top(ui_page_build_wifi);
                } else if (ui_shell_sub_is(ui_page_build_wifi)) {
                    ui_shell_rebuild_sub();
                }
                /* **主页面也要重建**：设置页的 WiFi 卡片、待机页的图标
                 * 都是 builder 里一次性读 netwifi_is_ready() 的静态文本，
                 * 不重建就会一直停在"未连接"（用户报的正是这个）。 */
                ui_shell_rebuild_page(UI_PG_SETTINGS);
                ui_shell_rebuild_page(UI_PG_IDLE);
            } else {
                if (ui_shell_sub_is(ui_page_build_wifi)) ui_shell_rebuild_sub();
            }
        }
    }

    /* OTA 更新页不会自己刷新：检查完成/下载进度变化时重建当前子页。
     * 状态栏 1s 刷新一次，所以进度条至少每秒前进一次，不会卡在 0。 */
    if (ui_shell_sub_is(ui_page_build_update)) {
        static int last_st = -1, last_prog = -99;
        const ota_info_t *oi = ota_get_info();
        int st = oi ? (int)oi->state : (int)OTA_ST_IDLE;
        int prog = oi ? oi->progress : -1;
        if (st != last_st || (st == (int)OTA_ST_DOWNLOADING && abs(prog - last_prog) >= 2)) {
            last_st = st;
            last_prog = prog;
            ui_shell_rebuild_sub();
            return;                 /* 子页已重建，后面的 header 比较下一拍再做 */
        }
    }

    /* 待机风格/壁纸主题变化会改变右上角功率字色，结构比较看不出来；
     * 单独检测这个组合并强制重建状态栏，避免切回经典页后还残留黑字。 */
    {
        static int last_hdr_style = -1;
        int hdr_style = ui_state()->idle_style * 2 + ui_state()->wall_theme;
        if (hdr_style != last_hdr_style) {
            last_hdr_style = hdr_style;
            s_hdr_idle = -1;
        }
    }

    int idle = (s_page == UI_PG_IDLE && s_cur_off == shell_page_offset(UI_PG_IDLE)) ? 1 : 0;
    if (idle != s_hdr_idle) { s_hdr_idle = idle; shell_header(idle); return; }

    /* 内容比较：只有真变了才重建，避免每帧 clean+重建造成闪烁 */
    char t[8], d[16], l[16], p[12];
    int alert = 0, wl = 0;
    gather_header_text(t, sizeof(t), d, sizeof(d), l, sizeof(l), p, sizeof(p),
                       &alert, &wl);

    bool structural = strcmp(t, s_hdr_time) || strcmp(d, s_hdr_date) ||
                      strcmp(l, s_hdr_link) || alert != s_hdr_alert ||
                      wl != s_hdr_wl;

    if (structural) {
        snprintf(s_hdr_time, sizeof(s_hdr_time), "%s", t);
        snprintf(s_hdr_date, sizeof(s_hdr_date), "%s", d);
        snprintf(s_hdr_link, sizeof(s_hdr_link), "%s", l);
        snprintf(s_hdr_pwr,  sizeof(s_hdr_pwr),  "%s", p);
        s_hdr_alert = alert;
        s_hdr_wl = wl;
        /* ⚠ 必须按**当前页面形态**重画，不能写死 0（完整状态栏）。
         * 踩过的坑：这里写 shell_header(0)，而本函数每 200ms 跑一次，
         * 只要时间分钟数一变就把完整状态栏画回去，**覆盖掉待机页的精简形态**
         * —— 于是待机页上"大钟 21:08 + 状态栏 21:08"两份时间并排，
         * 用户报的"待机页状态栏要隐藏时间日期，重复了"就是这个。 */
        shell_header(s_hdr_idle == 1 ? 1 : 0);
    } else if (strcmp(p, s_hdr_pwr)) {
        /* 只有功率文字变化：原地改 label，**不 clean 整条状态栏**。
         * 波形页每秒刷新曲线时功率也在变，整栏 clean+重建会闪一下。 */
        snprintf(s_hdr_pwr, sizeof(s_hdr_pwr), "%s", p);
        if (g_pwr_label) {
            lv_label_set_text(g_pwr_label, p);
        } else {
            shell_header(s_hdr_idle == 1 ? 1 : 0);
        }
    }
}

/**
 * 状态栏只在「异常角标」那一小段可点，点它进异常提示页。
 *
 * 为什么按 x 判断而不是给角标单独挂热区：
 * 状态栏是常驻层，里面混着文字/图标，逐个加热区会互相遮挡；
 * 而整层可点又会吃掉页面点击（状态栏覆盖整个屏幕高度）。
 * 折中：整层可点，但只认 x 落在角标范围的那一下，其余位置直接返回。
 */
static void header_alert_cb(lv_event_t *e)
{
    if (s_sub || s_hdr_alert != 1) return;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t pt;
    lv_indev_get_point(ind, &pt);

    /* 热区已限定在角标范围内（见 ui_shell_build），这里只需确认真的有异常。
     * 保留坐标判断作为二次保险，防止热区尺寸被改动后误触。 */
    if (s_hdr_alert == 1 && pt.x >= 360 && pt.x <= 500 && pt.y <= 26) {
        ui_shell_open_sub_top(ui_page_build_fault);
    }
}

/* ---------------- 页码点层 ---------------- */

static void shell_dots(int page)
{
    if (!g_dots) return;
    int ord = shell_page_ordinal(page);
    if (ord < 0) ord = 0;
    lv_obj_clean(g_dots);
    uiw_page_dots(g_dots, ord, shell_visible_pages());
}

/* ---------------- 偏移 ---------------- */

#if LV_USE_SNAPSHOT
static void snap_refresh(int page)
{
    if (!s_snap_ready && g_snap == NULL) return;
    if (page < 0 || page >= UI_SHELL_PAGES || !g_snap_img[page]) return;

    lv_image_set_src(g_snap_img[page], NULL);
    if (g_snap_buf[page]) {
        lv_draw_buf_destroy(g_snap_buf[page]);
        g_snap_buf[page] = NULL;
    }
    lv_obj_t *p = g_page_obj[page];
    if (!p) { s_snap_ready = false; return; }

    lv_obj_update_layout(p);
    lv_draw_buf_t *b = lv_snapshot_take(p, LV_COLOR_FORMAT_RGB565);
    if (!b) {
        s_snap_ready = false;
        ESP_LOGW(TAG, "页面 %d 快照失败，滑动回退实时渲染", page);
        return;
    }
    g_snap_buf[page] = b;
    lv_image_set_src(g_snap_img[page], b);

    /* 统计非零像素：全 0 说明快照其实是黑图 */
    uint32_t nz = 0;
    const uint8_t *d = (const uint8_t *)b->data;
    size_t px = (size_t)b->header.w * b->header.h;
    for (size_t i = 0; i < px; i++) {
        if (d[i * 2] || d[i * 2 + 1]) nz++;
    }
    s_snap_nz[page] = nz;
}

static void snap_init(void)
{
    g_snap = lv_obj_create(g_root);
    /* 必须和 g_pages 一样宽 6×560：容器只有 560 宽时，image 1..5 会被
     * 容器裁剪，滑动时第一页移出后就是黑屏，直到 snap_end 切回实时页。 */
    lv_obj_set_size(g_snap, UIW_W * UI_SHELL_PAGES, UIW_H);
    lv_obj_set_pos(g_snap, 0, 0);
    lv_obj_set_style_bg_opa(g_snap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_snap, 0, 0);
    lv_obj_set_style_radius(g_snap, 0, 0);
    lv_obj_set_style_pad_all(g_snap, 0, 0);
    lv_obj_remove_flag(g_snap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(g_snap, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(g_snap, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(g_snap, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        lv_obj_t *img = lv_image_create(g_snap);
        lv_obj_set_pos(img, i * UIW_W, 0);
        lv_obj_set_size(img, UIW_W, UIW_H);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_SCROLLABLE);
        g_snap_img[i] = img;
    }

    s_snap_ready = true;
    for (int i = 0; i < UI_SHELL_PAGES; i++) snap_refresh(i);
    if (!s_snap_ready) {
        lv_obj_add_flag(g_snap, LV_OBJ_FLAG_HIDDEN);
        ESP_LOGW(TAG, "快照缓存未就绪，页面滑动仍走实时渲染");
    }
}

static void snap_begin(void)
{
    if (!s_snap_ready || !g_snap || s_snap_on) return;
    s_snap_on = true;
    lv_obj_add_flag(g_pages, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(g_snap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(g_snap, -s_cur_off);
    /* 显示快照层后立即标脏：否则第一帧可能还是“页面已隐藏、快照还没画”的黑屏 */
    lv_obj_invalidate(g_snap);
}

static void snap_end(void)
{
    if (!s_snap_on) return;
    s_snap_on = false;
    if (g_snap) lv_obj_add_flag(g_snap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(g_pages, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(g_pages, -s_cur_off);
    /* 整屏标脏：g_pages 从隐藏恢复时，子对象可能还没有 dirty 标记，
     * 只 invalidate(g_pages) 会先黑一帧再显示页面。 */
    lv_obj_invalidate(lv_screen_active());

    /* 停稳后更新当前页快照：下一次从这一页拖走时，至少当前页是新的。
     * 拖动中（s_dragging=1）不要拍，避免把正在拖的中间态存进去。 */
    if (!s_dragging) snap_refresh(s_page);
}
#else
static void snap_refresh(int page) { LV_UNUSED(page); }
static void snap_init(void) { }
static void snap_begin(void) { }
static void snap_end(void) { }
#endif

static void apply_offset(int off, int page)
{
    s_cur_off = off;
    lv_obj_set_x(g_pages, -off);
    if (s_snap_on) lv_obj_set_x(g_snap, -off);

    /* ⚠ **只在容器真正对齐到某一页时**才动状态栏和页码。
     *
     * 原来无条件按 (page==0 && off==0) 判断 idle、按 page != s_page 重建页码，
     * 而拖动过程中 off 是连续变化的、page 是四舍五入出来的 —— 于是
     *   · 手指从端口页往回拖，off 接近 0 时 idle 反复 0/1 切换
     *     → shell_header() 里 lv_obj_clean + 重画，状态栏**整块闪烁/跳动**
     *       （这就是"状态栏自己跑走"）
     *   · 跨页阈值附近 page 反复变
     *     → 页码点每帧重建，同样闪
     * 对齐判据：off 恰好等于 page*W，说明此刻停在整页上。
     * 拖动中间态只平移内容，不碰这两层。 */
    if (off == shell_page_offset(page)) {
        /* 快照动画到达目标页：切回实时页 */
        if (s_snap_on && page == s_page) snap_end();

        /* 页面从离屏区滑入时，DIRECT 帧缓冲里可能还没有该页的子对象
         * （波形页的 lv_chart 最明显：第一次进入会看到空图，直到再点一次
         * 触发重建）。对齐到整页时强制重绘一次页面容器，保证曲线立即出现。 */
        lv_obj_invalidate(g_pages);

        int idle = (page == UI_PG_IDLE) ? 1 : 0;
        if (idle != s_hdr_idle) { s_hdr_idle = idle; shell_header(idle); }
        if (page != s_page)     { shell_dots(page); }
    }
}

static void page_anim_cb(void *var, int32_t v)
{
    LV_UNUSED(var);
    int ord = (v + UIW_W / 2) / UIW_W;
    if (ord < 0) ord = 0;
    if (ord > shell_visible_pages() - 1) ord = shell_visible_pages() - 1;
    apply_offset(v, shell_page_at(ord));
}

/* 波形页在开机时就被 build 了一次，那时历史环形还是空的；
 * 如果之后只是滑过去而不点端口/模式，lv_chart 会一直是空图。
 * 进入波形页后延迟重建一次（等翻页动画结束），用当前历史重新画。 */
static void wave_entry_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    if (s_sub || s_page != UI_PG_WAVE) return;
    ui_shell_rebuild_page(UI_PG_WAVE);
}

static void go_page_ex(int page, float release_vx)
{
    if (page < 0) page = 0;
    if (page > UI_SHELL_PAGES - 1) page = UI_SHELL_PAGES - 1;
    if (!shell_page_visible(page)) {
        /* 目标页被隐藏：按当前排列顺序找它后面的第一个可见页，否则向前找。 */
        int alt = -1;
        int pos = shell_order_pos(page);
        for (int i = pos + 1; i < UI_SHELL_PAGES; i++) {
            int p = ui_state()->page_order[i];
            if (shell_page_visible(p)) { alt = p; break; }
        }
        for (int i = pos - 1; i >= 0 && alt < 0; i--) {
            int p = ui_state()->page_order[i];
            if (shell_page_visible(p)) { alt = p; break; }
        }
        if (alt < 0) alt = shell_page_at(0);
        page = alt;
    }
    ESP_LOGI(TAG, "go_page -> %d (from off=%d)", page, s_cur_off);

    int prev_page = s_page;
    if (prev_page != page && page == UI_PG_WAVE) {
        lv_timer_t *t = lv_timer_create(wave_entry_cb, SNAP_MS + 40, NULL);
        lv_timer_set_repeat_count(t, 1);
    }

    /* ⚠ guard 必须在这里设，不能只在 poll_drag 的松手分支设。
     * 实测时序（注释里的数字是真实日志）：
     *   8569 手指抬起 → 8570 ACT_WAVE_PORT → 8614 go_page(2)
     *   → rebuild_page 建波形页阻塞约 100ms → 8721 poll_drag 才跑，
     *     此时才检测到"松手"，dx=0 算出 target=1 → 8721 go_page(1) 拉回去。
     * 也就是说：**页面重建的阻塞让"松手"事件晚于"翻页动作"到达**，
     * 松手分支设置的 guard 已经来不及了。
     * 放到 go_page 里，任何来源的翻页都会立刻锁住后续触摸。 */
    s_page = page;

    int from = s_cur_off;
    int to   = shell_page_offset(page);
    if (from == to) { apply_offset(to, page); return; }

    int snap_ms = SNAP_MS;
    if (release_vx != 0.0f) {
        float av = fabsf(release_vx);
        if (av >= 700.0f) snap_ms = 120;
        else if (av >= 350.0f) snap_ms = 150;
        else snap_ms = 200;
    }
    /* guard只覆盖本次动画+30ms余量，不再固定220ms：快速甩页(120ms)结束后
     * 立刻再滑下一页不会被旧guard吞掉。 */
    s_snap_guard_ms = (uint32_t)(esp_timer_get_time() / 1000) + (uint32_t)snap_ms + 30u;

    /* 吸附动画用预渲染快照，避免每帧重排两页的对象树 */
    snap_begin();

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &s_page);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_time(&a, snap_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, page_anim_cb);
    lv_anim_start(&a);

    shell_dots(page);
}

static void go_page(int page) { go_page_ex(page, 0.0f); }

void ui_shell_go_page(ui_page_t page) { go_page((int)page); }

/** 页面位图 / 主机在线状态变化时重排页面。每帧由 UI 任务调用。 */
void ui_shell_visibility_tick(void)
{
    uint32_t sig = ui_state()->page_mask & UI_PAGE_MASK_ALL;
    if (shell_wol_visible()) sig |= UI_PAGE_BIT(UI_PG_WOL);
    else                     sig &= ~UI_PAGE_BIT(UI_PG_WOL);
    sig = sig * 33u + ui_state()->page_order_rev;
    if (sig == s_vis_sig) return;
    s_vis_sig = sig;
    shell_relayout_pages();

    if (!shell_page_visible(s_page)) {
        go_page(s_page);
    } else {
        int off = shell_page_offset(s_page);
        if (off != s_cur_off) {
            lv_anim_delete(&s_page, page_anim_cb);
            apply_offset(off, s_page);
        }
    }
    shell_dots(s_page);
}

/* 性能探针临时加载过页面 screen 后，恢复 shell 自己的根 screen。 */
void ui_shell_reload_root(void)
{
    if (g_root) lv_screen_load(g_root);
}

/* 性能探针：重建并显示指定页，返回页面对象。只给调试通道用。 */
void ui_shell_probe_show(int page)
{
    if (page < 0 || page >= UI_SHELL_PAGES) return;
    ui_shell_rebuild_page((ui_page_t)page);
    apply_offset(shell_page_offset(page), page);
}

lv_obj_t *ui_shell_probe_obj(int page)
{
    if (page < 0 || page >= UI_SHELL_PAGES) return NULL;
    return g_page_obj[page];
}

int ui_shell_cur_page(void) { return s_page; }

bool ui_shell_snap_ready(void)
{
#if LV_USE_SNAPSHOT
    return s_snap_ready;
#else
    return false;
#endif
}

int ui_shell_snap_ok_count(void)
{
#if LV_USE_SNAPSHOT
    int n = 0;
    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        if (s_snap_nz[i] > 1000) n++;
    }
    return n;
#else
    return 0;
#endif
}

/* ---------------- 滑动 ---------------- */

static void drag_reset(void)
{
    s_down_prev = 0;
    s_dragging  = 0;
    s_drag_dx   = 0;
}

static void on_root_pressed(lv_event_t *e)
{
    if (s_sub) return;                  /* 子页里不接管，交给具体控件 */
    if (s_snap_on) snap_end();          /* 动画中手指按下：先切回实时页 */
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t pt;
    lv_indev_get_point(ind, &pt);

    lv_anim_delete(&s_page, page_anim_cb);   /* 打断进行中的吸附 */
    s_drag_x0   = pt.x;
    s_drag_base = s_cur_off;
    s_drag_dx   = 0;
    s_suppress_click = 0;
    s_dragging  = 1;
}

static void on_root_pressing(lv_event_t *e)
{
    if (s_sub || !s_dragging) return;
    lv_indev_t *ind = lv_indev_active();
    if (!ind) return;
    lv_point_t pt;
    lv_indev_get_point(ind, &pt);

    s_drag_dx = pt.x - s_drag_x0;

    int off = s_drag_base - s_drag_dx;
    int lim = (shell_visible_pages() - 1) * UIW_W;
    if (off < 0)   off = 0;
    if (off > lim) off = lim;

    int pg = (off + UIW_W / 2) / UIW_W;
    if (pg < 0) pg = 0;
    if (pg > shell_visible_pages() - 1) pg = shell_visible_pages() - 1;

    apply_offset(off, shell_page_at(pg));
}

static void on_root_released(lv_event_t *e)
{
    if (s_sub || !s_dragging) return;
    s_dragging = 0;

    int off    = s_drag_base - s_drag_dx;
    int ord    = (off + UIW_W / 2) / UIW_W;
    if (ord < 0) ord = 0;
    if (ord > shell_visible_pages() - 1) ord = shell_visible_pages() - 1;

    /* 明显拖动过就别把这次松手当成对卡片的点击 */
    if (s_drag_dx <= -CLICK_SLOP || s_drag_dx >= CLICK_SLOP)
        s_suppress_click = 1;

    go_page(shell_page_at(ord));
}

/**
 * 拖动后的第一次点击要吞掉。
 *
 * 用 LVGL 的 LV_EVENT_CLICKED 冒泡到 g_root 来拦截：
 * 子控件的 CLICKED 会先冒泡到 g_root，此时 s_suppress_click 为真就
 * 用 lv_event_stop_bubbling 阻止后续处理... 但那样子控件的回调已经执行了。
 *
 * 所以正确的位置是在 **uiw_click 的动作派发处**判断 —— 见 ui_widgets.c
 * 的 uiw_act()。这里只负责置位与清零，ui.c 派发前检查。
 */
bool ui_shell_suppress_click_consume(void)
{
    if (s_suppress_until_ms &&
        (uint32_t)(esp_timer_get_time() / 1000) > s_suppress_until_ms) {
        s_suppress_click = 0;
        s_suppress_until_ms = 0;
    }
    if (!s_suppress_click) return false;
    s_suppress_click = 0;
    s_suppress_until_ms = 0;
    return true;
}

void ui_shell_ignore_next_touch(void)
{
    s_ignore_touch = 1;
    s_suppress_click = 1;
    /* 唤醒那一下如果最终没有派发 CLICKED，也不能一直吞掉下一次点击。 */
    s_suppress_until_ms = (uint32_t)(esp_timer_get_time() / 1000) + 300;
}

/* ---------------- 子页 ---------------- */

/**
 * 关掉对象树里的滚动，并让事件冒泡到 g_root。
 *
 * ── 为什么这里要加 EVENT_BUBBLE（关键）──────────────────────
 * LVGL 9 与 LVGL 8 的一个重要差异：**事件默认不冒泡**，
 * 必须显式 `LV_OBJ_FLAG_EVENT_BUBBLE` 才会传给父对象。
 * 而翻页/滑动的 PRESSED / PRESSING / RELEASED 全挂在 g_root 上，
 * 触摸命中的却是页面里的子对象（页面根、卡片、按钮）。
 * 不冒泡 → g_root 永远收不到按压 → **滑动完全失效**，
 * 表现正是"手机桌面式的翻页没有实现"。
 *
 * 所以：任何在页面里的对象都要带上冒泡位，让它能被 g_root 看到。
 * 放在 disable_scroll 里做，是因为它本来就会遍历整棵对象树。
 *
 * ── 为什么要跳过带 UI_FLAG_KEEP_SCROLL 的对象 ──────────────
 * 原来这里无脑 remove SCROLLABLE，把「选择省份」的列表也禁掉了 ——
 * 那个列表在 ui_pages_weather.c 里刚设好 SCROLLABLE + 竖向滚动，
 * 紧接着 sub_open() 调 disable_scroll 又给摘掉，于是选省份滚不动。
 * 现在带标记的容器保留滚动能力。
 */
static void disable_scroll(lv_obj_t *o)
{
    if (lv_obj_has_flag(o, UI_FLAG_KEEP_SCROLL)) {
        /* 需要滚动的容器：保留 SCROLLABLE，但仍要让事件冒泡上去 */
        lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
        uint32_t n = lv_obj_get_child_count(o);
        for (uint32_t i = 0; i < n; i++) disable_scroll(lv_obj_get_child(o, i));
        return;
    }
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++) disable_scroll(lv_obj_get_child(o, i));
}

/* 子页左上的「←」是画出来的图形，不可点；盖一个透明热区接成"返回"。
 * 64×44 是手指能稳定点中的下限：原来 72×38 在 560×170 的小屏上也偏矮，
 * 单手拿着设备时很容易点空。 */
static void sub_back_hit(lv_obj_t *s)
{
    lv_obj_t *hit = lv_obj_create(s);
    lv_obj_set_pos(hit, 0, 0);
    lv_obj_set_size(hit, 64, 44);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(hit, 0, 0);
    lv_obj_set_style_radius(hit, 0, 0);
    lv_obj_set_style_pad_all(hit, 0, 0);
    lv_obj_remove_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(hit, back_hit_cb, LV_EVENT_CLICKED, NULL);
}

static void back_hit_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    ESP_LOGI(TAG, "back_hit 触发");
    ui_shell_back();
}

static void sub_open(ui_page_builder_t builder, ui_page_builder_t parent)
{
    if (!builder) return;

    /* 旧子页直接删，不走「先 load 主页面再删」——那会在中间闪一帧 */
    if (s_sub) {
        lv_obj_t *old = s_sub;
        s_sub = NULL;
        s_sub_builder = NULL;
        lv_obj_delete(old);
    }
    s_sub_parent = parent;

    lv_obj_t *s = builder();
    if (!s) { ESP_LOGE(TAG, "子页 builder 返回 NULL"); return; }
    ESP_LOGI(TAG, "open_sub builder=%p parent=%p", (void *)builder, (void *)parent);
    s_sub = s;
    s_sub_builder = builder;

    disable_scroll(s);
    sub_back_hit(s);

    lv_screen_load(s);
}

void ui_shell_open_sub(ui_page_builder_t builder, ui_page_builder_t parent)
{
    sub_open(builder, parent);
}

void ui_shell_open_sub_top(ui_page_builder_t builder)
{
    sub_open(builder, NULL);
}

void ui_shell_back(void)
{
    ESP_LOGI(TAG, "back: s_sub=%p parent=%p", (void *)s_sub, (void *)s_sub_parent);
    /* 有返回目标就先回那个子页（例：检查更新 → 关于）。
     * 回退时把 parent 置空，于是从「关于」再按返回才回主页面，
     * 不会两个子页互相弹来弹去。 */
    if (s_sub_parent) {
        ui_page_builder_t p = s_sub_parent;
        sub_open(p, NULL);
        return;
    }

    if (!s_sub) return;
    lv_obj_t *old = s_sub;
    s_sub = NULL;
    s_sub_builder = NULL;
    s_sub_parent = NULL;

    lv_screen_load(g_root);
    apply_offset(shell_page_offset(s_page), s_page);
    lv_obj_delete(old);
}

/* ---------------- RELEASED 事件：只用来判"这次松手算不算点击" ----------------
 *
 * ⚠ 为什么必须单独用 LVGL 的 RELEASED，而不是在 poll_drag 里判：
 *   LVGL 在一次 lv_timer_handler 内先派发 RELEASED，再派发 CLICKED；
 *   而 poll_drag 在 lv_timer_handler **之前**跑，那一帧读到的触点缓存
 *   还是"按下"状态（indev 还没读新值），于是松手分支来不及设 suppress，
 *   CLICKED 已经带着 ACT_SUB 跑完了 —— 表现为"滑动后依然误触卡片"。
 *   实测日志：poll_drag 按下 → 松开 → ACT 1（中间没有 poll_drag 松手）。
 *
 * 这里只做一件事：拿 poll_drag 已累计的位移判断"是滑动还是点按"，
 * 是滑动就置 suppress，后面的 ui_do_act 会把它吞掉。
 * 位移由 poll_drag 维护（300ms 内有几十次采样，值已经准了）。
 */
static void on_released_evt(lv_event_t *e)
{
    LV_UNUSED(e);
    if (s_sub) return;
    if (s_drag_dx > CLICK_SLOP || s_drag_dx < -CLICK_SLOP) {
        s_suppress_click = 1;
        ESP_LOGI(TAG, "RELEASED: 横向位移 %d，吞掉随后的点击", s_drag_dx);
    } else if (s_drag_dy > CLICK_SLOP || s_drag_dy < -CLICK_SLOP) {
        s_suppress_click = 1;
        ESP_LOGI(TAG, "RELEASED: 竖直位移 %d，吞掉随后的点击", s_drag_dy);
    }
}

/* ---------------- 轮询式拖拽（替代 LVGL 事件） ---------------- */

/* 为什么不用 LVGL 的 PRESSED/PRESSING/RELEASED：
 *   ① PRESSING 的 event param 是"被按的对象"而不是 indev，
 *      lv_indev_get_vect() 读到的是垃圾位移（模拟器上实测踩过）；
 *   ② LVGL 9 的事件默认不冒泡，要额外给整棵对象树设 EVENT_BUBBLE 才能
 *      让 g_root 收到，链条脆弱；
 *   ③ 实测"能拖动但松手不吸附" —— 因为 PRESSING 没稳定更新累计位移，
 *      松手时 dx=0，target 算出来还是当前页，于是弹回原位。
 *
 * 所以照模拟器 sim/win/main_win.c 的 drag_feed() 改成**主循环轮询**：
 *   每帧读一次触点缓存，自己维护"按下/拖动/松开"状态机。
 * 触点由 ui_indev 的 read_cb 采样并缓存，这里不重复访问 I2C。
 */
static int s_poll_down;        /* 上一帧是否按下 */
static int s_poll_up_cnt;      /* 连续读到“没按”的次数，防触摸瞬时掉点误判松手 */
static uint32_t s_seen_press_seq; /* 已处理到的按下沿序号 */
static bool s_drag_started;    /* 本次手势已越过DRAG_START_SLOP，才允许移动页面 */



static int s_poll_base;        /* 按下瞬间的容器偏移 */

/* 甩页速度估计：记录最近约140ms的手指x采样，松手时用位移/时间得到px/s。
 * 手机桌面式判定 = 实际位移 + 速度*惯性外推，而不是只看固定距离阈值。 */
#define SWIPE_VEL_SAMPLES       24
#define SWIPE_VEL_WINDOW_MS     140u
#define SWIPE_FLING_MIN_VX      350.0f   /* px/s：达到即视为甩动 */
#define SWIPE_FLING_COAST_S     0.12f    /* 松手后继续滑动的等效时间 */
typedef struct { uint32_t t_ms; int x; } swipe_vel_sample_t;
static swipe_vel_sample_t s_vel_samples[SWIPE_VEL_SAMPLES];
static int s_vel_n;

static uint32_t swipe_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void swipe_vel_reset(int x)
{
    s_vel_n = 0;
    s_vel_samples[s_vel_n++] = (swipe_vel_sample_t){ swipe_now_ms(), x };
}

static void swipe_vel_push(int x)
{
    swipe_vel_sample_t s = { swipe_now_ms(), x };
    if (s_vel_n >= SWIPE_VEL_SAMPLES) {
        memmove(&s_vel_samples[0], &s_vel_samples[1],
                sizeof(swipe_vel_sample_t) * (SWIPE_VEL_SAMPLES - 1));
        s_vel_n = SWIPE_VEL_SAMPLES - 1;
    }
    s_vel_samples[s_vel_n++] = s;
}

static float swipe_velocity(void)
{
    if (s_vel_n < 2) return 0.0f;
    int newest = s_vel_n - 1;
    int oldest = newest;
    while (oldest > 0 &&
           (s_vel_samples[newest].t_ms - s_vel_samples[oldest - 1].t_ms) <= SWIPE_VEL_WINDOW_MS) {
        oldest--;
    }
    uint32_t dt = s_vel_samples[newest].t_ms - s_vel_samples[oldest].t_ms;
    if (dt < 20u) return 0.0f;
    return (float)(s_vel_samples[newest].x - s_vel_samples[oldest].x) * 1000.0f / (float)dt;
}

/* 吸附动画期间忽略"新的按下"。
 *
 * 为什么需要：松手瞬间手指常有一次抖动（或用户马上又碰屏幕），
 * poll_drag 会把它当成新的拖动起点，先 lv_anim_delete() 打断吸附动画，
 * 结果是**画面停在两页之间**，而且之后再怎么滑都从那个错误基准算。
 * 这就是"吸附经常卡在页和页之间、手感一顿一顿"的直接原因。
 * 冷却窗口取略大于吸附时长，保证动画跑完。 */


void ui_shell_poll_drag(void)
{
    /* 子页里不接管翻页（子页有自己的返回/滚动） */
    if (s_sub) { s_poll_down = 0; return; }

    /* WOL 长按进行中：手指轻微移动绝不能被全局翻页手势接管，
     * 否则页面被拖动/翻走，长按定时器随页面销毁而中断。 */
    if (ui_page_wol_holding()) {
        s_poll_down = 0;
        s_poll_up_cnt = 0;
        s_dragging = 0;
        s_drag_started = false;
        s_drag_dx = 0;
        s_drag_dy = 0;
        return;
    }

    uint16_t x = 0, y = 0;
    bool pressed = false;
    if (!ui_indev_last_point(&x, &y, &pressed)) return;
    int down = pressed ? 1 : 0;

    /* 快速连续点击时，两次点击的间隔可能不到 4 帧松手去抖时间，旧的
     * 状态机就会把第二次按下当成第一次的延续，用两次点击的坐标差算
     * 成 dx，看起来轻轻点两下却瞬移翻页。按下沿序号变化 → 强制开始
     * 一次全新的手势。 */
    {
        uint32_t seq = ui_indev_press_seq();
        if (seq != s_seen_press_seq) {
            s_seen_press_seq = seq;
            s_poll_down = 0;
            s_poll_up_cnt = 0;
            s_dragging = 0;
            s_drag_started = false;
            s_drag_dx = 0;
            s_drag_dy = 0;
            s_ignore_touch = 0;
        }
    }

    /* 去抖：触摸 IC 偶尔会在手指还按着时返回 1~2 帧“无触点”。
     * 旧逻辑会立刻走松手分支并 go_page，表现就是“手指没松自己翻页”。
     * 连续 4 帧（约 32ms）都没按，才认为真的松手。 */
    if (!down && s_poll_down) {
        if (++s_poll_up_cnt < 4) {
            s_poll_down = 1;
            return;
        }
    } else if (down) {
        s_poll_up_cnt = 0;
    }

    if (down && !s_poll_down) {
        /* 吸附动画还没跑完时，整段忽略这次触摸（见 s_ignore_touch 的说明） */
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (now < s_snap_guard_ms) {
            s_ignore_touch = 1;
        }
    }

    if (s_ignore_touch) {
        if (!down) {
            ESP_LOGW(TAG, "poll_drag: 本次触摸被 guard 忽略（down->up）");
            s_ignore_touch = 0;
        }
        s_poll_down = down;
        return;
    }

    if (down && !s_poll_down) {
        /* 按下：打断进行中的吸附，记起点 */
        lv_anim_delete(&s_page, page_anim_cb);
        s_poll_x0   = (int)x;
        s_poll_y0   = (int)y;
        s_poll_base = s_cur_off;
        s_drag_dx   = 0;
        s_drag_dy   = 0;
        swipe_vel_reset((int)x);
        ESP_LOGI(TAG, "poll_drag 按下 x=%d base=%d", (int)x, s_poll_base);
        s_suppress_click = 0;
        s_dragging  = 1;
        s_drag_started = false;

    } else if (down && s_poll_down) {
        /* 拖动：跟手平移（同时记录竖直位移，用于区分"滚动"和"点击"） */
        s_drag_dx = (int)x - s_poll_x0;
        s_drag_dy = (int)y - s_poll_y0;
        swipe_vel_push((int)x);
        if (!s_drag_started) {
            if (abs(s_drag_dx) < DRAG_START_SLOP && abs(s_drag_dy) < DRAG_START_SLOP) {
                /* 纯抖动：页面不动、不建快照，松手仍按点击处理 */
                s_poll_down = down;
                return;
            }
            s_drag_started = true;
            s_suppress_click = 1;   /* 已移动超过死区，这不是一次点击 */
        }
        int lim = (shell_visible_pages() - 1) * UIW_W;
        /* 第一页继续向前(右) / 最后一页继续向后(左)：手机桌面式橡皮筋。
         * 外滑不换页，但允许带阻尼地把当前页拉出一段距离；松手后
         * go_page_ex(s_page) 会把它吸附回原页。 */
        bool outward = (s_poll_base <= 0 && s_drag_dx > 0) ||
                       (s_poll_base >= lim && s_drag_dx < 0);
        int off;
        int pg;
        if (outward) {
            int over = abs(s_drag_dx);
            int damped = over * 35 / 100;          /* 边缘阻力约65% */
            if (damped > 140) damped = 140 + (damped - 140) / 4;
            off = (s_drag_dx > 0) ? s_poll_base - damped : s_poll_base + damped;
            pg = s_poll_base / UIW_W;              /* 始终仍是边界原页 */
        } else {
            off = s_poll_base - s_drag_dx;
            if (off < 0)   off = 0;
            if (off > lim) off = lim;
            pg = (off + UIW_W / 2) / UIW_W;
            if (pg < 0) pg = 0;
            if (pg > shell_visible_pages() - 1) pg = shell_visible_pages() - 1;
        }

        /* 手指拖动超过阈值后，切到预渲染快照层：
         * 继续移动的是图片，不再实时重排两页对象树。
         * 点击不切换（阈值内），所以普通点按仍落到真实控件上。 */
        if (!s_snap_on && s_snap_ready &&
            abs(s_drag_dx) >= CLICK_SLOP && abs(s_drag_dx) > abs(s_drag_dy)) {
            snap_refresh(s_page);
            snap_begin();
            s_suppress_click = 1;
        }

        apply_offset(off, shell_page_at(pg));

    } else if (!down && s_poll_down) {
        swipe_vel_push((int)x);
        float release_vx = s_drag_started ? swipe_velocity() : 0.0f;
        /* 松手：如果刚刚有翻页动作（guard 生效中），这次松手必须忽略 ——
         * 否则会用"过期的 dx"把刚翻过去的页面拉回来（见 go_page 里的说明）。 */
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (now_ms < s_snap_guard_ms) {
            s_poll_down = 0;
            s_dragging = 0;
            return;
        }

        /* 手机桌面式翻页判定：实际位移 + 松手速度*惯性外推。
         * - 慢拖：仍需超过 W/3(约186px) 才翻页（保持原来的易于回弹手感）
         * - 甩动(|vx|>=350px/s)：速度外推0.12s；只需外推位移超过
         *   W/6(约93px)就翻页，所以短促轻扫也能翻页
         * - 速度方向与位移相反时会抵消外推，抵消后可吸回原页/正确吸附
         * 每次手势最多翻一页，避免异常高速样本连跳多页。 */
        s_dragging = 0;
        if (s_drag_started) s_suppress_click = 1;
        bool was_drag = s_drag_started;
        s_drag_started = false;
        int start  = s_poll_base / UIW_W;
        int target = start;
        if (was_drag) {
            float projected_dx = (float)s_drag_dx + release_vx * SWIPE_FLING_COAST_S;
            float limit = fabsf(release_vx) >= SWIPE_FLING_MIN_VX ?
                          (float)(UIW_W / 6) : (float)(UIW_W / 3);
            if (projected_dx <= -limit)      target = start + 1;
            else if (projected_dx >= limit)  target = start - 1;
            if (target > start + 1) target = start + 1;
            if (target < start - 1) target = start - 1;
        }
        if (target < 0) target = 0;
        if (target > shell_visible_pages() - 1) target = shell_visible_pages() - 1;

        /* 只有**真的换了页**才吞掉紧接着的点击。
         *
         * 判据不能只看位移：位移 30px 但没跨页（两页之间来回晃）时，
         * 用户的本意仍是点按，不该吞。反之位移再小，只要跨页了，
         * 松手位置就可能压在卡片上，必须吞。
         * 用"起始页 != 目标页"判断，直接对应语义。 */
        ESP_LOGW(TAG, "poll_drag 松手: start=%d target=%d dx=%d dy=%d vx=%.0fpx/s ignore=%d",
                 start, target, s_drag_dx, s_drag_dy, (double)release_vx, s_ignore_touch);

        /* 只要**横向滑动明显**就吞掉这次点击。
         *
         * 原来写 `target != start`（只有真翻页才吞），漏掉一种情况：
         * 用户想滑回开机页但没滑够 1/3，target 仍等于起始页 →
         * 不吞点击 → 松手位置压在设置卡片上，直接进了子页。
         * 横向移动超过 CLICK_SLOP(25px) 已经足以说明"这是滑动不是点按"，
         * 此时无论翻没翻页都不该触发按钮。 */
        if (target != start) s_suppress_click = 1;
        if (s_drag_dx > CLICK_SLOP || s_drag_dx < -CLICK_SLOP) s_suppress_click = 1;

        /* 竖直滑动（想滚动列表）也不要当成点击。
         * 主页面上竖直拖 = 用户以为能滚，松手若压在卡片上会误进子页。 */
        if (s_drag_dy > CLICK_SLOP || s_drag_dy < -CLICK_SLOP) {
            if (abs(s_drag_dy) > abs(s_drag_dx)) s_suppress_click = 1;
        }

        if (target != start) {
            go_page_ex(shell_page_at(target), release_vx);
        } else if (s_cur_off != shell_page_offset(s_page)) {
            /* 只是小抖动/没到翻页阈值：回弹到原页；不要调用 go_page 让
             * 普通点击也触发整页吸附和 guard。 */
            go_page_ex(s_page, release_vx);
        }
        /* guard 由 go_page 只在真正产生位移动画时设置 */

    } else {
        s_dragging = 0;
    }

    s_poll_down = down;
}

bool ui_shell_in_sub(void) { return s_sub != NULL; }

bool ui_shell_sub_is(ui_page_builder_t b)
{
    return s_sub != NULL && s_sub_builder == b;
}

void ui_shell_rebuild_sub(void)
{
    if (!s_sub || !s_sub_builder) return;

    /* 城市页重建（点省份/点城市）要保留左侧列表的滚动位置，
     * 否则列表会跳回顶部，而右边已经显示新省份的城市 —— 用户会以为点错了。 */
    if (ui_shell_sub_is(ui_page_build_city)) ui_city_save_scroll();

    lv_obj_t *old = s_sub;
    lv_obj_t *s = s_sub_builder();
    if (!s) return;
    s_sub = s;

    disable_scroll(s);
    sub_back_hit(s);
    lv_screen_load(s);

    /* 旧页异步删：等新页加载后再删，中间不会出现空白帧 */
    if (old) lv_obj_delete_async(old);
}

/* ---------------- 重建单个主页面（原地，无动画） ---------------- */

void ui_shell_rebuild_page(ui_page_t page)
{
    int idx = (int)page;
    if (idx < 0 || idx >= UI_SHELL_PAGES) return;

    ui_page_root_fn_t b = ui_pages_builder(page);
    if (!b) return;

    lv_obj_t *old = g_page_obj[idx];
    lv_obj_t *nw  = b(g_pages);
    if (!nw) return;

    lv_obj_set_pos(nw, shell_page_offset(idx), 0);
    disable_scroll(nw);
    g_page_obj[idx] = nw;

    if (old) lv_obj_delete_async(old);

    /* 页面内容变了，快照要跟着更新；否则滑动时看到旧画面 */
    snap_refresh(idx);
}

/* ---------------- 建立整个界面 ---------------- */

/** 递归统计对象数（含子对象）。用于上板确认"6 页全常驻"的实际规模。 */
static int count_objs(lv_obj_t *o)
{
    int n = 1;
    uint32_t c = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < c; i++) n += count_objs(lv_obj_get_child(o, i));
    return n;
}

void ui_shell_build(void)
{
    /* 六页建在同一个宽容器里：宽 6×560，滑动只改这个容器的 x */
    g_root = lv_obj_create(NULL);
    lv_obj_set_size(g_root, UIW_W, UIW_H);
    lv_obj_set_style_bg_color(g_root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(g_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(g_root, 0, 0);
    lv_obj_set_style_radius(g_root, 0, 0);
    lv_obj_set_style_pad_all(g_root, 0, 0);
    /* 根容器必须可点，否则收不到 PRESSED/PRESSING，滑动整个失效 */
    lv_obj_add_flag(g_root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_scrollbar_mode(g_root, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(g_root, LV_OBJ_FLAG_SCROLLABLE);

    g_pages = lv_obj_create(g_root);
    lv_obj_set_size(g_pages, UIW_W * UI_SHELL_PAGES, UIW_H);
    lv_obj_set_pos(g_pages, 0, 0);
    lv_obj_set_style_bg_opa(g_pages, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_pages, 0, 0);
    lv_obj_set_style_radius(g_pages, 0, 0);
    lv_obj_set_style_pad_all(g_pages, 0, 0);
    lv_obj_remove_flag(g_pages, LV_OBJ_FLAG_SCROLLABLE);
    /* 双保险：g_pages 宽 3360（6×560），一旦被判定可滚就会在**底部**画一条
     * 横向滚动条 —— 位置正好压在页码点(y≈158)上，看起来就是"底部多了个滑块、
     * 页码不见了"。这里显式关掉滚动条显示。 */
    lv_obj_set_scrollbar_mode(g_pages, LV_SCROLLBAR_MODE_OFF);
    /* ⚠ **必须冒泡**：LVGL 9 的事件默认不冒泡，逐层都要显式设位。
     * 链条是 卡片 → 页面根 → g_pages → g_root，
     * disable_scroll() 只覆盖到"页面根及其子对象"，**漏了 g_pages 本身**，
     * 于是 RELEASED 走到 g_pages 就断了，g_root 上挂的 on_released_evt
     * 永远不触发 —— 表现为"滑动后依然误触卡片"。 */
    lv_obj_add_flag(g_pages, LV_OBJ_FLAG_EVENT_BUBBLE);

    s_vis_sig = ui_state()->page_mask & UI_PAGE_MASK_ALL;
    if (shell_wol_visible()) s_vis_sig |= UI_PAGE_BIT(UI_PG_WOL);
    else                     s_vis_sig &= ~UI_PAGE_BIT(UI_PG_WOL);
    s_vis_sig = s_vis_sig * 33u + ui_state()->page_order_rev;
    /* 七页依次建好，随后按页面位图/在线状态重排 */
    for (int i = 0; i < UI_SHELL_PAGES; i++) {
        ui_page_root_fn_t b = ui_pages_builder((ui_page_t)i);
        if (!b) {
            ESP_LOGW(TAG, "页面 %d 无 builder，跳过", i);
            continue;
        }
        /* **必须传 g_pages**：页面要成为横向容器的子对象才能被滑动显示。
         * 曾经让页面自己 uiw_screen(NULL) 建独立 screen，
         * 结果是 6 块孤立屏谁也没显示，表现为"有背光无画面"。 */
        lv_obj_t *p = b(g_pages);
        if (!p) continue;
        lv_obj_set_pos(p, i * UIW_W, 0);
        disable_scroll(p);
        g_page_obj[i] = p;
    }

    shell_relayout_pages();
    /* 快照层放在页面之上、状态栏/页码点之下 */
    snap_init();
    shell_relayout_pages();
#if SNAP_DEBUG_SHOW
    lv_obj_add_flag(g_pages, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(g_snap, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(g_snap, 0);
#endif

    /* 状态栏与页码点必须在 g_pages 之后建，这样它们叠在上层
     * （LVGL 的 z 序按创建顺序，后建在上） */
    /* ⚠ 状态栏层**只有 30 像素高**，不是整屏。
     * 模拟器 sim/main.c 就是 shell_layer(g_root, W, 30, 1)：
     *   · 高度 30 恰好覆盖状态栏内容（时间/日期/徽标在 y=5..23）
     *   · 不遮挡下方页面的触摸区域
     * 之前做成整屏高度（还设了 CLICKABLE），把整个屏幕的触摸都吃掉了，
     * 表现为"所有按钮点不动、滑动也没反应"。尺寸本身就是半个 bug。 */
    g_header = lv_obj_create(g_root);
    lv_obj_set_size(g_header, UIW_W, 24);
    lv_obj_set_pos(g_header, 0, 0);
    lv_obj_set_style_bg_opa(g_header, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_header, 0, 0);
    lv_obj_set_style_radius(g_header, 0, 0);
    lv_obj_set_style_pad_all(g_header, 0, 0);
    lv_obj_remove_flag(g_header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(g_header, LV_SCROLLBAR_MODE_OFF);

    g_dots = lv_obj_create(g_root);
    lv_obj_set_size(g_dots, UIW_W, UIW_H);
    lv_obj_set_pos(g_dots, 0, 0);
    lv_obj_set_style_bg_opa(g_dots, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(g_dots, 0, 0);
    lv_obj_set_style_radius(g_dots, 0, 0);
    lv_obj_set_style_pad_all(g_dots, 0, 0);
    lv_obj_remove_flag(g_dots, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(g_dots, LV_SCROLLBAR_MODE_OFF);
    lv_obj_remove_flag(g_dots, LV_OBJ_FLAG_CLICKABLE);   /* 页码点不吃触摸 */

    /* 状态栏层：**整层不接触摸**，只在异常角标那一小块放热区。
     *
     * ⚠ 这里踩过一个大坑：原来给 g_header 加了 LV_OBJ_FLAG_CLICKABLE，
     * 而它是**整屏 560×170** 大小。LVGL 的命中测试从最上层开始找第一个
     * CLICKABLE 对象 —— 结果所有触摸都被这块透明层吃掉，
     * 下面页面的按钮、卡片、滑块**全部点不动**。
     * 而且它只在自己的 CLICKED 里判断 x 范围，其余位置直接 return，
     * 于是"点了没反应"却也不报错，极难查。
     *
     * 现在：g_header 保持整屏只用于绘制（背景透明、不接触摸），
     * 单独建一个小热区接异常角标的点击。
     * 触摸于是能落到页面对象上，配合 disable_scroll 里加的
     * EVENT_BUBBLE，滑动事件也能冒泡到 g_root。
     */
    lv_obj_remove_flag(g_header, LV_OBJ_FLAG_CLICKABLE);
    disable_scroll(g_header);

    /* 异常角标热区：位置与 header_alert_cb 的判断一致（x 368~486, y 0~30）。
     *
     * ⚠ **必须挂在 g_root 上，不能挂在 g_header 里。**
     * 踩过的坑：shell_header() 每次刷新都 lv_obj_clean(g_header)，
     * 会把挂在里面的热区一起删掉。而状态栏 200ms 刷一次，
     * 这个热区连 200ms 都活不过 —— 表现就是"异常提示永远点不开"。
     * 挂到 g_root 后它是独立一层，不受状态栏重绘影响。 */
    lv_obj_t *alert_hit = lv_obj_create(g_root);
    g_alert_hit = alert_hit;
    lv_obj_set_pos(alert_hit, 368, 0);
    lv_obj_set_size(alert_hit, 118, 30);
    lv_obj_set_style_bg_opa(alert_hit, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(alert_hit, 0, 0);
    lv_obj_set_style_radius(alert_hit, 0, 0);
    lv_obj_set_style_pad_all(alert_hit, 0, 0);
    lv_obj_remove_flag(alert_hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(alert_hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(alert_hit, LV_OBJ_FLAG_HIDDEN);   /* 待机页默认隐藏 */
    lv_obj_add_event_cb(alert_hit, header_alert_cb, LV_EVENT_CLICKED, NULL);

    /* 初始页优先使用上位机设置的默认页面；若该页当前不可见才回退到
     * 翻页顺序中的第一个可见页。 */
    int first_page = ui_state()->default_page;
    if (!shell_page_visible(first_page)) first_page = shell_page_at(0);
    s_page = first_page;
    s_hdr_idle = (first_page == UI_PG_IDLE) ? 1 : 0;
    /* 页面容器里可见页按 page_order 排布。默认页不一定在第一个槽位，
     * 必须把页面容器初始偏移直接对齐到它的槽位，否则首帧仍显示第一个
     * 槽位（例如设置页），之后一有翻页指令就跳到另一个页面。 */
    s_cur_off = shell_page_offset(first_page);
    apply_offset(s_cur_off, s_page);
    drag_reset();

    /* RELEASED 事件只用来判"这次松手算不算点击"（见 on_released_evt）。
     * 位移/吸附仍由 poll_drag 轮询负责，两者分工不重叠。 */
    lv_obj_add_event_cb(g_root, on_released_evt, LV_EVENT_RELEASED, NULL);

    /* 滑动**不挂 LVGL 事件**，改由 ui_shell_poll_drag() 在主循环轮询驱动。
     * 见该函数的说明：PRESSING 取不到可靠位移，实测"松手不吸附"。
     * 旧的三个回调（on_root_pressed/pressing/released）保留代码但不再注册，
     * 万一以后要回退有参考。 */

    shell_header(s_hdr_idle);      /* 待机页才精简状态栏（只留 WiFi） */
    shell_dots(s_page);

    lv_screen_load(g_root);

    /* 构建完成后打一份规模与内存。
     * 这条日志在上板首启时很有用：
     *   · "对象 NNN" 若远超预期（模拟器同版约 260），说明某页建了重复控件
     *   · "内部回退 M 次" 若持续增长，说明 PSRAM 不足，该退回方案 B
     * 注意这些数字要在 update_layout 之后才准确。 */
    lv_obj_update_layout(g_root);
    ESP_LOGI(TAG, "界面已建立：%d 页 / 对象 %d 个 / 容器宽 %d",
             UI_SHELL_PAGES, count_objs(g_root), UIW_W * UI_SHELL_PAGES);
    ui_lv_mem_dump();
}
