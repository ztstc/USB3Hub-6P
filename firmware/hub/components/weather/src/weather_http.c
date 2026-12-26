/**
 * @file weather_http.c
 * @brief apihz 天气/定位的 HTTP 拉取实现（后台低频任务）
 *
 * 设计取舍：
 *   ① **不用定时器中断里发请求**：HTTP 要几百 ms 到几秒，必须在独立任务里跑。
 *   ② **一次请求有超时**：连不上就快速失败，不能把任务卡死（否则再也不重试）。
 *   ③ **失败保留旧值**：断网时屏上继续显示上次的天气，不清空。
 *   ④ **互斥保护**：网络任务写、UI 任务读，靠一把锁拷贝快照。
 *   ⑤ URL 里带凭据：**不要打日志**（屏在公共场合，key 上屏等于挂墙上）。
 */

#include "weather_http.h"
#include "weather_cfg.h"

#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include "esp_heap_caps.h"

static const char *TAG = "whttp";

/* 拉取间隔：apihz 按次计费，30 分钟足够（天气变化本来就慢） */
#define WEATHER_INTERVAL_MS   (30 * 60 * 1000)
/* 失败后的重试间隔（退避，避免断网时疯狂重试浪费配额） */
#define WEATHER_RETRY_MS      (5 * 60 * 1000)
/* 单次 HTTP 超时 */
#define HTTP_TIMEOUT_MS       8000
/* 响应缓冲：apihz 天气返回约 400~600 字节，给 1.5KB 余量 */
#define HTTP_BUF_SZ           1536

typedef struct {
    char buf[HTTP_BUF_SZ];
    int  len;
    bool overflow;
} http_acc_t;

static SemaphoreHandle_t s_lock;
static weather_data_t    s_wd;          /* 最近一次成功的天气 */
static ip_loc_t          s_loc;
static bool              s_wd_ok;
static bool              s_loc_ok;
static int64_t           s_last_ok_us = -1;     /* 上次成功时刻 */
static volatile bool     s_force;       /* 立即刷新请求 */
static TaskHandle_t      s_task;

static uint32_t s_next_wait_ms = WEATHER_INTERVAL_MS;

/* 手动城市 / 自动定位开关的来源（由 ui 层注入，避免 weather 依赖 ui） */
static const char *(*s_city_provider)(void);
static weather_auto_provider_t s_auto_provider;

void weather_set_city_provider(const char *(*cb)(void))
{
    s_city_provider = cb;
}

void weather_set_auto_provider(weather_auto_provider_t cb)
{
    s_auto_provider = cb;
}

/* ---------------- HTTP 收集 ---------------- */

static esp_err_t http_evt_cb(esp_http_client_event_t *e)
{
    http_acc_t *acc = (http_acc_t *)e->user_data;
    if (!acc) return ESP_OK;

    if (e->event_id == HTTP_EVENT_ON_DATA && e->data_len > 0) {
        if (acc->len + e->data_len >= HTTP_BUF_SZ) {
            /* 超长不拼接，标记失败：截断的 JSON 解析必然失败，
             * 拼一半进去只会让 weather_parse 报一个看不出原因的错误。 */
            acc->overflow = true;
            return ESP_OK;
        }
        memcpy(acc->buf + acc->len, e->data, e->data_len);
        acc->len += e->data_len;
        acc->buf[acc->len] = '\0';
    }
    return ESP_OK;
}

/**
 * 发一次 GET，把响应体读进 acc。
 *
 * @return ESP_OK 表示拿到了**非空响应体**（业务是否成功要另看 code）
 */
static esp_err_t http_get(const char *url, http_acc_t *acc)
{
    acc->len = 0;
    acc->overflow = false;
    acc->buf[0] = '\0';

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .event_handler = http_evt_cb,
        .user_data = acc,
        /* 证书包由项目统一配置（见 sdkconfig 的 MBEDTLS_CERTIFICATE_BUNDLE），
         * 这里不开 skip_cert_common_name_check —— apihz 的证书是正常的。 */
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 512,
    };

    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_ERR_NO_MEM;

    esp_err_t err = esp_http_client_perform(c);
    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(c);
        if (status != 200) {
            ESP_LOGW(TAG, "HTTP %d", status);
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    esp_http_client_cleanup(c);

    if (err == ESP_OK && acc->overflow) {
        ESP_LOGW(TAG, "响应超过缓冲（%d B），放弃本帧", HTTP_BUF_SZ);
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && acc->len == 0) {
        err = ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

/* ---------------- URL 拼装 ---------------- */

/**
 * 天气 URL。注意 sheng 与 place 是中文，必须 URL 编码。
 *
 * apihz 的天气接口接受"省 + 地名"，两者都要传。只传 place 时
 * 同名地区（如"朝阳"）可能查到别处，带上省能显著提高命中率。
 */
static void build_weather_url(char *out, size_t cap, const char *sheng, const char *place)
{
    /* 中文参数用 %XX 编码。这里只需要编码省市两个短串，
     * 手写比引入 url_encode 组件省事（且不会因为依赖变动而失效）。 */
    char enc_sheng[64], enc_place[64];
    size_t o = 0;
    for (const char *p = sheng; *p && o + 4 < sizeof(enc_sheng); p++) {
        /* UTF-8 每字节都编码成 %XX。apihz 接受这种标准形式。 */
        o += (size_t)snprintf(enc_sheng + o, sizeof(enc_sheng) - o, "%%%02X", (unsigned char)*p);
    }
    enc_sheng[o ? o : 0] = '\0';

    o = 0;
    for (const char *p = place; *p && o + 4 < sizeof(enc_place); p++) {
        o += (size_t)snprintf(enc_place + o, sizeof(enc_place) - o, "%%%02X", (unsigned char)*p);
    }
    enc_place[o ? o : 0] = '\0';

    snprintf(out, cap,
             "https://cn.apihz.cn/api/tianqi/tqyb.php?id=%s&key=%s&sheng=%s&place=%s",
             wcfg_id(), wcfg_key(), enc_sheng, enc_place);
}

/* ---------------- 两个具体请求 ---------------- */

static bool do_weather(const char *sheng, const char *place)
{
    char url[320];
    build_weather_url(url, sizeof(url), sheng, place);

    http_acc_t *acc = heap_caps_malloc(sizeof(*acc), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!acc) acc = heap_caps_malloc(sizeof(*acc), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!acc) return false;

    bool ok = false;
    if (http_get(url, acc) == ESP_OK) {
        weather_data_t wd;
        memset(&wd, 0, sizeof(wd));
        if (weather_parse(acc->buf, &wd)) {
            if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
                s_wd = wd;
                s_wd_ok = true;
                s_last_ok_us = esp_timer_get_time();
                xSemaphoreGive(s_lock);
            }
            ESP_LOGI(TAG, "天气已更新：%s %s / %.1f°C / %s",
                     wd.sheng, wd.shi, (double)wd.temp_c, wd.weather);
            ok = true;
        } else {
            /* 保留旧值：断网/秘钥错时屏上继续显示上次结果 */
            ESP_LOGW(TAG, "天气解析失败（code=%d），保留上次数据",
                     weather_json_code(acc->buf));
        }
    }

    heap_caps_free(acc);
    return ok;
}

static bool do_location(void)
{
    /* td 是"是否返回运营商"的低价值字段，填 1 即可 */
    char url[256];
    snprintf(url, sizeof(url),
             "https://cn.apihz.cn/api/ip/chaapi.php?id=%s&key=%s&td=1",
             wcfg_id(), wcfg_key());

    http_acc_t *acc = heap_caps_malloc(sizeof(*acc), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!acc) acc = heap_caps_malloc(sizeof(*acc), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!acc) return false;

    bool ok = false;
    if (http_get(url, acc) == ESP_OK) {
        ip_loc_t loc;
        memset(&loc, 0, sizeof(loc));
        if (ip_loc_parse(acc->buf, &loc)) {
            if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
                s_loc = loc;
                s_loc_ok = true;
                xSemaphoreGive(s_lock);
            }
            ESP_LOGI(TAG, "定位已更新：%s %s", loc.sheng, loc.shi);
            ok = true;
        } else {
            ESP_LOGW(TAG, "定位解析失败（code=%d）", weather_json_code(acc->buf));
        }
    }

    heap_caps_free(acc);
    return ok;
}

/* ---------------- 后台任务 ---------------- */

static bool net_ready(void)
{
    /* 直接问 netwifi 会引入循环依赖（netwifi 已 REQUIRE weather 做凭据页面），
     * 所以这里用 esp_netif 判断"是否有默认路由 + 拿到 IP"，
     * 等价于"能上网"，且不依赖 netwifi 组件。 */
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!n) return false;
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(n, &ip) != ESP_OK) return false;
    return ip.ip.addr != 0;
}

static void weather_task(void *arg)
{
    (void)arg;

    /* 首次启动先等 10 秒：给 WiFi 一点时间连上，别一上来就失败一次 */
    vTaskDelay(pdMS_TO_TICKS(10000));

    for (;;) {
        if (wcfg_configured() && net_ready()) {
            /* 自动定位是否开启由 UI 注入；关掉时必须走手动城市，
             * 不能因为 s_loc_ok 还留着上一轮的 true 就继续用定位城市。 */
            bool want_loc = s_auto_provider ? s_auto_provider() : true;
            bool loc_ok = false;

            if (want_loc && !s_loc_ok) {
                do_location();
            }
            loc_ok = s_loc_ok;

            const char *sheng = NULL, *place = NULL;
            char city_buf[24] = { 0 };

            /* 自动定位开启：优先用定位结果；手动模式或定位失败才用手动城市。 */
            if (want_loc && loc_ok) {
                if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(50)) == pdTRUE) {
                    snprintf(city_buf, sizeof(city_buf), "%s", s_loc.sheng);
                    sheng = city_buf;
                    place = s_loc.shi;
                    xSemaphoreGive(s_lock);
                }
            }

            if (!place) {
                /* 手动城市：由界面层注入的回调提供 */
                const char *manual = s_city_provider ? s_city_provider() : NULL;
                if (!manual || !manual[0]) manual = "广州";
                snprintf(city_buf, sizeof(city_buf), "%s", manual);
                place = city_buf;
                sheng  = "";
            }

            bool ok = do_weather(sheng, place);
            /* 自动定位开着但没定到位置：5 分钟后再试一次定位，
             * 不要因为天气本身成功就把定位失败拖到 30 分钟后。 */
            s_next_wait_ms = (want_loc && !loc_ok)
                             ? WEATHER_RETRY_MS
                             : (ok ? WEATHER_INTERVAL_MS : WEATHER_RETRY_MS);
        } else {
            /* 没网或没配凭据：等 30 秒再看，别空转 */
            s_next_wait_ms = 30 * 1000;
        }

        /* 分段等待，这样 weather_request_refresh() 能较快生效 */
        for (uint32_t waited = 0; waited < s_next_wait_ms; waited += 1000) {
            if (s_force) { s_force = false; break; }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        s_force = false;
    }
}

/* ---------------- 对外 ---------------- */

esp_err_t weather_http_start(void)
{
    if (s_task) return ESP_OK;

    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return ESP_ERR_NO_MEM;

    /* 栈 6KB：HTTP + TLS 握手比较吃栈（TLS 在独立任务里跑，
     * 但 esp_http_client 自身也要几百字节）。 */
    if (xTaskCreate(weather_task, "weather", 6144, NULL, 3, &s_task) != pdPASS) {
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "天气服务已启动（间隔 %d 分钟）", WEATHER_INTERVAL_MS / 60000);
    return ESP_OK;
}

bool weather_get(weather_data_t *out)
{
    if (!out || !s_lock) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) != pdTRUE) return false;
    bool ok = s_wd_ok;
    if (ok) *out = s_wd;
    xSemaphoreGive(s_lock);
    return ok;
}

int weather_age_sec(void)
{
    if (s_last_ok_us < 0) return -1;
    return (int)((esp_timer_get_time() - s_last_ok_us) / 1000000);
}

void weather_request_refresh(void)
{
    s_force = true;
}

bool weather_get_location(ip_loc_t *out)
{
    if (!out || !s_lock) return false;
    if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) != pdTRUE) return false;
    bool ok = s_loc_ok;
    if (ok) *out = s_loc;
    xSemaphoreGive(s_lock);
    return ok;
}
