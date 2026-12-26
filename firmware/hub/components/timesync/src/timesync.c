/**
 * @file timesync.c
 * @brief SNTP 校时 + 编译期兜底（UTC+8）
 *
 * 任务模型（只有一个任务，串行做完三件事）：
 *   ① 等 WiFi 关联到 IP（失败就 30s 后重试，不阻塞系统其它部分）
 *   ② esp_netif_sntp_init(wait_for_sync=false) + sync_wait(20s)
 *   ③ 成功 → 每 CONFIG_TIMESYNC_RESYNC_HOURS 小时 esp_netif_sntp_start() 重新同步
 *      失败 → 60s 后回到 ②，最多 5 轮，之后放弃（不影响开机）
 *
 * 为什么不用 esp_netif_sntp_init 的 wait_for_sync=true：
 *   那样 init 本身会阻塞到同步完成或超时，而这个任务要和"没网也要能开机"
 *   的路径共用，阻塞式 init 会让失败路径的日志和重试时机都变得难以推理。
 *
 * 为什么保留编译期兜底：
 *   没有它，设备在没配网的现场第一次开机时，屏幕上会是 1970 年，
 *   而 OTA 会以"证书未生效"失败——错误信息完全指不到真正原因。
 *   兜底让"时间大致正确"这件事在无网时也成立，同时 timesync_valid()
 *   仍能区分"真的校过时"（timesync_synced()）。
 */

#include "timesync.h"
#include "timesync_conv.h"
#include "netwifi.h"

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

static const char *TAG = "timesync";

/* 2025-01-01 00:00:00 UTC。早于它一定不是"可信时间" */
#define TS_VALID_AFTER   1735689600

#ifndef CONFIG_TIMESYNC_RESYNC_HOURS
#define TS_RESYNC_HOURS  6
#else
#define TS_RESYNC_HOURS  CONFIG_TIMESYNC_RESYNC_HOURS
#endif

static volatile bool s_synced;
static volatile bool s_started;
static volatile bool s_fallback;     /* 时间来自编译期 */

static void ts_set_timezone(void)
{
    /* POSIX TZ 串：CST-8 表示 UTC+8（符号是反的，别写成 CST+8） */
    setenv("TZ", "CST-8", 1);
    tzset();
}

/** 把 "__DATE__ __TIME__" 解析成 time_t；失败返回 0（解析逻辑在 timesync_conv.h，有单测） */
static time_t ts_build_time(void)
{
    ts_parts_t p;
    if (!ts_parse_build_time(__DATE__, __TIME__, &p)) return 0;

    struct tm tm = {
        .tm_year  = p.year - 1900,
        .tm_mon   = p.mon - 1,
        .tm_mday  = p.day,
        .tm_hour  = p.hour,
        .tm_min   = p.min,
        .tm_sec   = p.sec,
        .tm_isdst = 0,
    };
    /* 编译时间按本地时间理解，mktime 会按时区换算成 UTC */
    return mktime(&tm);
}

static void ts_apply_fallback(void)
{
    time_t now = time(NULL);
    if (now >= TS_VALID_AFTER) return;   /* 已经校过时，不覆盖 */

    time_t bt = ts_build_time();
    if (bt <= TS_VALID_AFTER) {
        ESP_LOGW(TAG, "编译期时间无效（%s %s），时钟停在 1970，OTA 需先联网", __DATE__, __TIME__);
        return;
    }

    struct timeval tv = { .tv_sec = bt, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    s_fallback = true;

    struct tm tm;
    localtime_r(&bt, &tm);
    ESP_LOGW(TAG, "无网络：用编译时间兜底 %04d-%02d-%02d %02d:%02d（OTA 证书校验可用）",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
}

/* 候选服务器列表（按优先级）。
 * 空字符串表示"这一档不启用"，组装时跳过 —— 这样 Kconfig 里留空就能减档，
 * 而不是被迫填满 4 个。 */
static const char *s_srv[] = {
    CONFIG_TIMESYNC_NTP_SERVER,
#ifdef CONFIG_TIMESYNC_NTP_SERVER2
    CONFIG_TIMESYNC_NTP_SERVER2,
#endif
#ifdef CONFIG_TIMESYNC_NTP_SERVER3
    CONFIG_TIMESYNC_NTP_SERVER3,
#endif
#ifdef CONFIG_TIMESYNC_NTP_SERVER4
    CONFIG_TIMESYNC_NTP_SERVER4,
#endif
};
#define SRV_MAX (sizeof(s_srv) / sizeof(s_srv[0]))

/* 实际生效的服务器（已过滤空串），供日志与 UI 显示 */
static const char *s_active[SRV_MAX];
static size_t      s_active_n;

/** 把 s_srv 过滤成 s_active。
 * 过滤逻辑（去 NULL / 去空串 / 去前后空白）在 timesync_conv.h 里，
 * 是纯函数、有 host 单测覆盖 —— 不内联在这里，避免"只在真机上才暴露"的边界问题。 */
static void srv_build_active(void)
{
    s_active_n = ts_srv_filter((char *const *)s_srv, SRV_MAX, s_active, TS_SRV_MAX);
}

/** 一轮 SNTP。返回 true 表示本次拿到时间 */
static bool ts_try_sync_once(void)
{
    static bool inited = false;

    if (!inited) {
        srv_build_active();
        if (s_active_n == 0) {
            ESP_LOGE(TAG, "没有可用的 NTP 服务器（Kconfig 里的地址全为空）");
            return false;
        }

        /* 多服务器回退依赖 lwIP 的原生行为：
         *   主服务器超时 / 收到 Kiss-of-Death / 报文解析失败时，
         *   sntp_try_next_server() 会自动切到列表里的下一个服务器重试。
         *   我们**不需要**自己轮询，只需把列表交给它。
         *
         * 前提：CONFIG_LWIP_SNTP_MAX_SERVERS 必须 >= 实际服务器数，
         * 否则 esp_sntp_config_t.servers[] 数组装不下会编译期报错。 */
        if (s_active_n > CONFIG_LWIP_SNTP_MAX_SERVERS) {
            ESP_LOGW(TAG, "启用了 %u 个服务器，超过 CONFIG_LWIP_SNTP_MAX_SERVERS=%d，"
                     "超出部分会被忽略", (unsigned)s_active_n, CONFIG_LWIP_SNTP_MAX_SERVERS);
            s_active_n = CONFIG_LWIP_SNTP_MAX_SERVERS;
        }

        /* 不用 ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE 宏：
         * 它的 servers 列表是**编译期**可变参数（ESP_SNTP_SERVER_LIST 就是
         * "{ __VA_ARGS__ }"），而我们这里是运行时过滤出来的列表，
         * 塞进去会导致数组初始化不完整。直接给结构体逐字段赋值最稳。 */
        esp_sntp_config_t cfg = {
            .smooth_sync         = false,
            .server_from_dhcp    = false,
            /* 必须为 true：esp_netif_sntp_init 只有在这个标志下才创建
             * sync_sem，否则后面的 esp_netif_sntp_sync_wait 会直接返回
             * ESP_ERR_INVALID_STATE。因为 start=false，init 本身不会阻塞。 */
            .wait_for_sync       = true,
            .start               = false,   /* 由本任务决定何时发起 */
            .sync_cb             = NULL,
            .renew_servers_after_new_IP = false,
            .ip_event_to_renew   = IP_EVENT_STA_GOT_IP,
            .index_of_first_server = 0,
            .num_of_servers      = s_active_n,
        };
        /* servers[] 是数组，不能写在指定初始化器里（必须放在最后且整体初始化）。
         * 用 memset 清零后逐个赋值：空位保持 NULL，lwIP 会跳过它们。 */
        memset(cfg.servers, 0, sizeof(cfg.servers));
        for (size_t i = 0; i < s_active_n; i++) {
            cfg.servers[i] = s_active[i];
        }

        esp_err_t e = esp_netif_sntp_init(&cfg);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "SNTP 初始化失败: %s", esp_err_to_name(e));
            return false;
        }
        inited = true;

        ESP_LOGI(TAG, "SNTP 已配置 %u 个服务器（超时自动回退）：", (unsigned)s_active_n);
        for (size_t i = 0; i < s_active_n; i++) {
            ESP_LOGI(TAG, "  [%u] %s%s", (unsigned)i + 1, s_active[i], i ? "（回退）" : "（主）");
        }
    }

    esp_netif_sntp_start();
    esp_err_t e = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(20000));
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "SNTP 同步超时/失败: %s", esp_err_to_name(e));
        return false;
    }

    s_synced = true;
    s_fallback = false;

    struct tm tm;
    time_t now = time(NULL);
    localtime_r(&now, &tm);
    ESP_LOGI(TAG, "SNTP 校时成功 %04d-%02d-%02d %02d:%02d:%02d（候选 %u 个服务器）",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, (unsigned)s_active_n);
    return true;
}

/* 有些网络能上 HTTPS，却屏蔽 UDP/123，SNTP 永远超时。此时用 HTTPS
 * 响应头里的 Date 校时：它同样是"网络真实时间"，不是编译时间。 */
static bool ts_http_date_once(void)
{
    const char *url = "https://raw.githubusercontent.com/ztstc/USB3Hub-6P/main/hub/release/manifest.json";
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .method = HTTP_METHOD_HEAD,
        .addr_type = HTTP_ADDR_TYPE_INET,
    };
    esp_http_client_handle_t cli = esp_http_client_init(&cfg);
    if (!cli) return false;

    bool ok = false;
    if (esp_http_client_perform(cli) == ESP_OK) {
        char *date = NULL;
        if (esp_http_client_get_response_header(cli, "Date", &date) == ESP_OK && date) {
            int day = 0, year = 0, hh = 0, mm = 0, ss = 0;
            char mon[4] = {0};
            if (sscanf(date, "%*3s, %d %3s %d %d:%d:%d",
                       &day, mon, &year, &hh, &mm, &ss) == 6) {
                static const char *mons[] = {
                    "Jan","Feb","Mar","Apr","May","Jun",
                    "Jul","Aug","Sep","Oct","Nov","Dec"
                };
                int month = 0;
                for (int i = 0; i < 12; i++) {
                    if (strcmp(mon, mons[i]) == 0) { month = i + 1; break; }
                }
                if (month) {
                    /* days_from_civil，UTC 天数 → epoch，避开 timegm 平台差异 */
                    int y = year - (month <= 2);
                    int era = (y >= 0 ? y : y - 399) / 400;
                    unsigned yoe = (unsigned)(y - era * 400);
                    unsigned doy = (unsigned)((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
                    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
                    int64_t days = (int64_t)era * 146097 + doe - 719468;
                    time_t t = (time_t)(days * 86400 + hh * 3600 + mm * 60 + ss);
                    if (t >= TS_VALID_AFTER) {
                        struct timeval tv = { .tv_sec = t, .tv_usec = 0 };
                        settimeofday(&tv, NULL);
                        s_synced = true;
                        s_fallback = false;
                        ok = true;
                        struct tm tm;
                        localtime_r(&t, &tm);
                        ESP_LOGI(TAG, "HTTP Date 校时成功 %04d-%02d-%02d %02d:%02d:%02d",
                                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                                 tm.tm_hour, tm.tm_min, tm.tm_sec);
                    }
                }
            }
        }
    }
    esp_http_client_cleanup(cli);
    if (!ok) ESP_LOGW(TAG, "HTTP Date 校时失败");
    return ok;
}

static void ts_task(void *arg)
{
    (void)arg;

    /* ① 等联网。没配网时这个循环会一直转，但每轮只睡 30s，几乎不占 CPU */
    while (!netwifi_is_ready()) {
        vTaskDelay(pdMS_TO_TICKS(30000));
    }

    /* ② 首次同步，最多 5 轮。SNTP 第一次失败就立刻试 HTTP Date，
     * 不要等 5 轮（那会黑着时间好几分钟）。 */
    bool ok = false;
    bool http_tried = false;
    for (int i = 0; i < 5 && !ok; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(60000));
        ok = ts_try_sync_once();
        if (!ok && !http_tried) {
            http_tried = true;
            /* NTP 被防火墙挡掉时，HTTPS 仍可能通：用响应头 Date 兜底。 */
            ok = ts_http_date_once();
        }
    }
    if (!ok) {
        ESP_LOGW(TAG, "首次校时未成功，保留编译期时间，%d 小时后再试", TS_RESYNC_HOURS);
    }

    /* ③ 周期性重同步。SNTP 客户端本身有漂移修正，这里只是防止长时间运行后的累积误差，
     *    以及"路由器重启导致 DNS 失效"之后不会再自动恢复的问题。 */
    while (1) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)TS_RESYNC_HOURS * 3600u * 1000u));
        if (!netwifi_is_ready()) continue;
        ts_try_sync_once();
    }
}

esp_err_t timesync_start(void)
{
    ts_set_timezone();
    ts_apply_fallback();

    if (s_started) return ESP_OK;
    if (xTaskCreate(ts_task, "timesync", 4096, NULL, 3, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    s_started = true;

    ESP_LOGI(TAG, "时间服务已启动（UTC+8，%d 小时重同步）", TS_RESYNC_HOURS);
    return ESP_OK;
}

bool timesync_valid(void)
{
    return time(NULL) >= TS_VALID_AFTER;
}

bool timesync_synced(void)
{
    return s_synced;
}

esp_err_t timesync_now(struct tm *out)
{
    if (!out) return ESP_ERR_INVALID_ARG;
    time_t now = time(NULL);
    if (now < TS_VALID_AFTER) return ESP_ERR_INVALID_STATE;
    localtime_r(&now, out);
    return ESP_OK;
}

const char *timesync_source_str(void)
{
    if (s_synced)   return "SNTP";
    if (s_fallback) return "编译期";
    return "未校时";
}
