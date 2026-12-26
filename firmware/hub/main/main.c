/**
 * @file main.c
 * @brief V0.2：BSP 冒烟测试 + OTA 接入
 *
 * 这一版验证"总线通、数据对、能升级"，UI 与网络协议在后续里程碑接入。
 */

#include <stdio.h>
#include <stdbool.h>
#include "bsp_board.h"
#include "bsp_display.h"
#include "ui_core.h"
#include "bsp_hub.h"
#include "netwifi.h"
#include "ota.h"
#include "timesync.h"
#include "weather_http.h"
#include "ui_state.h"
#include "weather_cfg.h"
#include "wol.h"
#include "hostlink.h"
#include "dsh_status.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app";

/* 开机后多久**开始**做自检（给 UI/总线留起步时间） */
#define OTA_VALID_DELAY_MS   (30 * 1000)
/* 自检的最长等待上限：到这个时间还没通过，就判定新固件有问题、不确认有效性，
 * 由引导器在下次上电时自动回滚到上一版。 */
#define OTA_SELFTEST_TIMEOUT_MS  (15 * 1000)
/* 首次自动检查延迟：别和 WiFi 关联抢，等网络稳了再查 */
#define OTA_FIRST_CHECK_MS   (5 * 60 * 1000)

/* 天气任务用：自动定位开关（UI 状态） */
static bool weather_auto_on(void)
{
    return ui_state()->ip_auto != 0;
}

/* 无网时不置 FAILED：那只是"还没连上"，不是升级出错 */
static void try_ota_check(void)
{
    if (!netwifi_is_ready()) {
        ESP_LOGW(TAG, "WiFi 未就绪，跳过本次 OTA 检查");
        return;
    }
    ota_check_async();
    /* 自动检查同样优先借助在线的上位机获取 manifest（HUB 的 WiFi 可能不能直连 GitHub）。 */
    if (hostlink_is_online()) hostlink_send_cmd("ota_check_host", 0, NULL, 0);
}

/**
 * 新固件自检：确认这次升级真的"能用"，而不是"能跑起来"。
 *
 * 为什么不能只等固定时长就 ota_mark_valid()：
 *   原来只 delay 30s 然后无条件确认。那样即使屏不亮、I2C 全挂、传感器全失联，
 *   固件也会被判定为"健康"并取消回滚 —— 等于把回滚保护关掉了。
 *   而 OTA 恰恰最需要保护的就是"能启动但功能坏了"这种半死不活的情况。
 *
 * 三条判据（都在真机上可观测）：
 *   ① ui_is_running()        —— 屏幕起来了（未启用显示时按无屏版本放行）
 *   ② bsp_display_ready()    —— 面板初始化真的成功（①的底层依据）
 *   ③ hub.seq 在递增        —— SMBus 与 CH637 通信正常（总线通、能采样）
 *
 * 任一不满足就等，等到超时仍不满足则**不确认**，交给引导器回滚。
 * 注意：这是"保守失败"设计 —— 宁可误判一次回滚，也不放过一个坏固件。
 */
static bool self_check_ok(void)
{
    const bsp_state_t *st = bsp_board_state();

    /* ① + ② 屏幕：显示已初始化时，UI 必须真的跑起来。
     * 未启用显示（CONFIG_BSP_ENABLE_DISPLAY=n）时 bsp_display_ready() 恒假，
     * 此时按"无屏版本"放行，不能因为它让每个无屏固件都被判定为坏固件。 */
    if (bsp_display_ready() && !ui_is_running()) return false;

    /* ③ 总线：hub.seq 是 SMBus 轮询序号，采集任务在跑它就会不断递增。
     * 判据是"两次采样之间它变过"，而不是"它非零" —— 前者才能证明采集还活着。
     *
     * ⚠ **demo 板必须跳过这一项** —— 这是踩过的坑：
     *   demo 板没有 CH637，bsp 侧明确"端口状态与速率跳过"，
     *   hub.seq 永远停在 0 不动。于是自检必然失败 → ota_mark_valid() 从不调用
     *   → bootloader 下次上电回滚到上一版。
     *   后果极具迷惑性：**烧录新固件能跑起来、日志是新的，但一重启就悄悄回到旧固件**，
     *   看起来像"改了代码没生效"，会让人反复怀疑改动本身。
     *   （这次就是被它骗了很久：探针数据冻结、优化无效，都是因为跑的是旧版。）
     *
     * 判据：本板有无 SMBus 设备。demo 板（OSPTEK）没有，必须放行；
     * 自绘主板有 CH637，仍然要查。 */
#if defined(CONFIG_BSP_BOARD_OSPTEK)
    /* demo 板：没有 SMBus 可查，只要屏幕/UI 正常就算通过 */
    (void)st;
    return true;
#else
    static uint32_t last_seq;
    static bool     have_prev;
    if (!st) return false;
    if (!have_prev) { last_seq = st->hub.seq; have_prev = true; return false; }
    if (st->hub.seq == last_seq) return false;      /* 没动 → 采集停摆 */
    last_seq = st->hub.seq;
    return true;
#endif
}

/* 等自检通过，最多 timeout_ms */
static bool wait_self_check(uint32_t timeout_ms)
{
    const uint32_t step = 200;
    uint32_t waited = 0;
    while (waited < timeout_ms) {
        if (self_check_ok()) return true;
        vTaskDelay(pdMS_TO_TICKS(step));
        waited += step;
    }
    return false;
}

static void ota_lifecycle_task(void *arg)
{
    (void)arg;

    /* 1) 先给 UI/总线起步时间，再做自检；通过才确认固件有效 */
    vTaskDelay(pdMS_TO_TICKS(OTA_VALID_DELAY_MS));
    if (wait_self_check(OTA_SELFTEST_TIMEOUT_MS)) {
        ota_mark_valid();
        ESP_LOGI(TAG, "自检通过（屏幕/总线正常），已确认固件有效");
    } else {
        /* 不确认：引导器会在下次上电时回滚到上一版。
         * 这里**故意不重启** —— 让用户还能看到失败的这一版现场（便于排障），
         * 也避免"刚升级就无限重启"的观感。 */
        ESP_LOGE(TAG, "自检未通过（屏幕或 SMBus 异常），不确认固件；下次上电将自动回滚");
        if (ota_pending_verify()) {
            /* OTA 新镜像等待确认：不能等用户手动断电，短暂保留现场后自动重启，
             * bootloader 看到 PENDING_VERIFY 未确认会切回旧分区。 */
            ESP_LOGW(TAG, "OTA 启动自检失败，5 秒后自动重启并由引导器回退旧固件");
            bsp_hub_quiesce();
            vTaskDelay(pdMS_TO_TICKS(5000));
            esp_restart();
        }
    }

    /* 2) 之后按周期检查（0 = 关闭自动检查，此时连首次检查也不做）。
     *    "自动更新"已按用户要求在 UI 层删除，固件侧必须同步关掉，
     *    否则屏幕上写着不自动更新、后台却在悄悄查版本。 */
    const int hours = CONFIG_OTA_AUTO_CHECK_HOURS;
    if (hours <= 0) {
        ESP_LOGI(TAG, "自动检查更新已关闭（CONFIG_OTA_AUTO_CHECK_HOURS=0），仅保留手动更新");
        vTaskDelete(NULL);
        return;
    }

    /* 3) 首次检查：等网络稳了再查，最多再等 30s */
    vTaskDelay(pdMS_TO_TICKS(OTA_FIRST_CHECK_MS - OTA_VALID_DELAY_MS));
    netwifi_wait_ready(30000);
    try_ota_check();

    while (1) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)hours * 3600u * 1000u));
        try_ota_check();
    }
}

#if CONFIG_WOL_SELFTEST_ON_BOOT
/**
 * 开机自检：等网络稳了发一次魔术包。
 *
 * 默认关闭——这会在开机 10 秒后真的把目标机唤醒。只有验证网卡灯
 * 或排查"到底发没发出去"时才临时打开（idf.py menuconfig → WOL）。
 */
static void wol_selftest_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(10000));

    uint8_t mac[WOL_MAC_LEN];
    if (wol_get_target(mac) != ESP_OK) {
        ESP_LOGW(TAG, "WOL 自检跳过：未配置目标 MAC");
    } else if (!netwifi_is_ready()) {
        ESP_LOGW(TAG, "WOL 自检跳过：WiFi 未就绪");
    } else {
        ESP_LOGW(TAG, "WOL 自检：发送魔术包到 %s（会真的唤醒目标机）", wol_target_str());
        wol_send(mac);
    }
    vTaskDelete(NULL);
}
#endif

static const char *ota_state_str(ota_state_t s)
{
    switch (s) {
    case OTA_ST_IDLE:        return "未检查";
    case OTA_ST_CHECKING:    return "检查中";
    case OTA_ST_UP_TO_DATE:  return "已最新";
    case OTA_ST_AVAILABLE:   return "有新版";
    case OTA_ST_DOWNLOADING: return "下载中";
    case OTA_ST_REBOOT:      return "待重启";
    case OTA_ST_FAILED:      return "失败";
    default:                 return "?";
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "USB3.0 Hub 智能固件启动");

    ESP_ERROR_CHECK(bsp_board_init());
    ESP_ERROR_CHECK(bsp_board_start());

    esp_err_t nw = netwifi_init();
    if (nw != ESP_OK) {
        ESP_LOGW(TAG, "WiFi 初始化失败: %s（OTA 自动检查会跳过）", esp_err_to_name(nw));
    }

    /* DSH 工作状态：局域网 UDP 19821 心跳，仅内存态，不依赖 USB 上位机。
     * 即使没插电脑/没配置 DeepSeek Key，两个余额页也能显示 DSH 在线状态。 */
    if (dsh_status_init() != ESP_OK) {
        ESP_LOGW(TAG, "DSH 状态接收任务启动失败（余额页将显示离线）");
    }

    /* WOL 依赖 NVS，必须排在 netwifi_init() 之后 */
    esp_err_t wl = wol_init();
    if (wl != ESP_OK) {
        ESP_LOGW(TAG, "WOL 初始化失败: %s", esp_err_to_name(wl));
    } else if (!wol_has_target()) {
        ESP_LOGW(TAG, "WOL 未配置目标 MAC，P4 远程开机页应显示“未设置”");
    }

    /* 时间基准：设时区 + 编译期兜底，联网后自动 SNTP 校时。
     * 必须在 OTA 之前启动——HTTPS 证书校验读的就是系统时间，
     * 没校时的时候 TLS 会以"证书未生效"失败，报错指向完全无关的地方。 */
    if (timesync_start() != ESP_OK) {
        ESP_LOGW(TAG, "时间服务启动失败（时钟将停在编译期时间）");
    }

    /* 天气数据源凭据：必须在 netwifi 之前读，配网页一打开就要能显示当前值。
     * 未配置不是错误 —— 天气功能会降级为「数据源未配置」，其余功能照常。 */
    wcfg_init();

    /* 天气拉取服务：低频后台任务，30 分钟一次（apihz 按次计费）。
     * 注入城市回调而不是让 weather 直接读 ui 的全局 ——
     * weather 是底层组件，依赖 ui 会形成循环依赖。 */
    weather_set_city_provider(ui_state_city);
    weather_set_auto_provider(weather_auto_on);
    if (weather_http_start() != ESP_OK) {
        ESP_LOGW(TAG, "天气服务启动失败，待机页天气将显示为暂无数据");
    }

#if CONFIG_WOL_SELFTEST_ON_BOOT
    xTaskCreate(wol_selftest_task, "wol_test", 3072, NULL, 3, NULL);
#endif

    /* 上位机链路走 7# 口的 USB CDC。放在 netwifi/wol 之后：
     * cfg 帧要调 netwifi_apply_config() 与 wol_set_target()。 */
    if (hostlink_init() != ESP_OK) {
        ESP_LOGW(TAG, "上位机链路初始化失败（USB CDC 不可用，性能页将无数据）");
    } else {
        /* 上位机通过 cfg 改写天气凭据后立刻拉一次，别等 30 分钟定时器。
         * weather 依赖 hostlink 的 json_lite，直接反向依赖会成环，
         * 所以用回调注册（见 hostlink.h 的说明）。 */
        hostlink_set_weather_changed_cb(weather_request_refresh);
    }

    if (ota_init() == ESP_OK) {
        xTaskCreate(ota_lifecycle_task, "ota_life", 3072, NULL, 2, NULL);
    }

    /* 显式引用 CPU 角标的数据源，建立链接依赖。
     *
     * 为什么需要这行：lvgl 的 lv_sysmon.c 是用**块作用域声明**
     *   uint32_t ui_cpu_get_idle_percent(void);
     * 来引用它的（没有头文件原型）。静态库按需提取成员，如果没有任何
     * "正常引用"指向 ui_cpu_stat.c.obj，它就不会被拉进链接 ——
     * 实测报 undefined reference to ui_cpu_get_idle_percent。
     * 用函数指针取地址才是真引用；`(void)func;` 只求值，编译器会忽略。 */
    extern uint32_t ui_cpu_get_idle_percent(void);
    uint32_t (*volatile cpu_idle_probe)(void) = ui_cpu_get_idle_percent;
    (void)cpu_idle_probe;

    /* 屏幕：放在最后启动。
     * 显示未启用时（CONFIG_BSP_ENABLE_DISPLAY=n）会返回 NOT_SUPPORTED，
     * 此时按"无屏版本"继续跑，不能 ESP_ERROR_CHECK 崩机。 */
#if CONFIG_BSP_LCD_COLOR_TEST
    /* 屏幕自检：定位偏色/滚动/寻址问题。正式固件务必关闭。 */
    extern void lcd_colortest_run(void);
    lcd_colortest_run();
#endif

    esp_err_t ui_err = ui_start();
    if (ui_err != ESP_OK) {
        ESP_LOGW(TAG, "UI 未启动（%s）：本机按无屏版本运行", esp_err_to_name(ui_err));
    }

    while (1) {
        /* 串口正在导出整屏（SHOTB..SHOTE 纯文本）时让路：
         * 周期性 printf 会插进截图数据中间，PC 端还原会缺行。 */
        if (ui_debug_busy()) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        const bsp_state_t *s = bsp_board_state();

        /* V1.7：故障位改为「疑似限流」只读推断位，不再是 FLAG# 硬证据 */
        printf("\n--- %.1fs  设备合计 %.1fW  上行 %s  预算%s  异常 0x%02X ---\n",
               (double)s->uptime_s, (double)s->port_w,
               s->hub.upstream_u3 ? "U3(5G)" : (s->hub.upstream_u2 ? "U2(480M)" : "未连接"),
               s->budget_alarm ? "估算超限" : "正常",
               s->anomaly_mask);

        for (int i = 0; i < BSP_MON_PORT_CH; i++) {
            const hub_port_t *p = &s->hub.port[i];
            const mon_sample_t *m = &s->mon[i];
            printf("  %d# %-5s %6.2fA %5.2fV %6.2fW  %s\n",
                   i + 1,
                   p->connected ? bsp_hub_speed_str(p->speed) : "空",
                   m->current_ma / 1000.0f,
                   m->vbus_mv / 1000.0f,
                   m->power_mw / 1000.0f,
                   (s->anomaly_mask & (1u << i)) ? "疑似限流(只读)" : "");
        }

        printf("  WOL 目标: %s\n", wol_target_str());

        const hostlink_state_t *h = hostlink_state();
        printf("  上位机: %s",
               h->online ? "在线" : (h->usb ? "USB 已连接但无心跳" : "未接入"));
        if (h->has_metrics) {
            printf("  CPU %.0f%% %d°C  GPU %s  RAM %.0f%%",
                   (double)h->cpu.usage, h->cpu.temp,
                   h->gpu.present ? "有" : "无",
                   (double)h->ram.percent);
        }
        printf("\n");

        /* 天气数据源只用脱敏串，绝不打 key 原文到日志（日志会被上位机收走） */
        if (wcfg_configured()) {
            printf("  天气源: 已配置 (id=%s key=%s)\n", wcfg_id_masked(), wcfg_key_masked());
        } else {
            printf("  天气源: 未配置\n");
        }

        const ota_info_t *o = ota_get_info();
        printf("  WiFi: %s  OTA: %s  当前 %s",
               netwifi_is_ready() ? "已连接" : "未连接",
               ota_state_str(o->state), o->cur_ver);
        if (o->state == OTA_ST_AVAILABLE)       printf("  → 可升级到 %s", o->new_ver);
        else if (o->state == OTA_ST_DOWNLOADING) {
            if (o->progress < 0) printf("  下载中（总量未知）");
            else                 printf("  %d%%", o->progress);
        }
        else if (o->state == OTA_ST_FAILED)      printf("  (%s)", o->err);
        printf("\n");

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
