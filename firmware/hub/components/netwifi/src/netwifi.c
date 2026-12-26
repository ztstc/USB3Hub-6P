/**
 * @file netwifi.c
 * @brief WiFi STA 联网状态 + SoftAP 配网页
 *
 * 与 docs/GUI与硬件功能对齐.md 一一对应：
 *   GUI「扫描网络」        -> netwifi_scan()
 *   GUI「手机配网」        -> netwifi_start_provisioning() -> GET / (SSID 下拉)
 *   手机网页提交密码       -> POST /connect -> netwifi_apply_config()
 *   GUI「忘记网络」        -> netwifi_forget()
 *   GUI「状态」行          -> netwifi_state_str()
 *
 * 凭据存在 NVS 命名空间 "netwifi" 的 "ssid"/"pass" 两个 key 里。
 */

#include "netwifi.h"

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "esp_mac.h"   /* esp_read_mac()：配网 AP 名由 WiFi STA MAC 派生 */
#include "esp_timer.h" /* 配对码 5 分钟有效期 + 锁定计时 */
#include "esp_random.h" /* esp_random()：生成配对码 */
#include "wol.h"       /* 配网页顺带设置 WOL 目标 MAC（设备屏没有输入键盘） */
#include "netwifi_captive.h"   /* DNS 劫持 + 强制门户探测响应 */
#include "weather_cfg.h"       /* apihz 凭据：配网页读/写，屏上脱敏显示 */

#ifndef CONFIG_NETWIFI_SSID
#define CONFIG_NETWIFI_SSID ""
#endif
#ifndef CONFIG_NETWIFI_PASSWORD
#define CONFIG_NETWIFI_PASSWORD ""
#endif
#ifndef CONFIG_NETWIFI_MAX_RETRY
#define CONFIG_NETWIFI_MAX_RETRY 0
#endif
#ifndef CONFIG_NETWIFI_AP_SSID
#define CONFIG_NETWIFI_AP_SSID "USBHub"   /* 前缀，运行时追加 MAC 后缀 */
#endif

#define NETWIFI_READY_BIT (1u << 0)
#define NVS_NS            "netwifi"

static const char *TAG = "netwifi";

static EventGroupHandle_t s_evt;
static bool               s_started;
static bool               s_has_cred;
static bool               s_prov;
static int                s_retry;
static char               s_ssid[NETWIFI_SSID_MAX];
static char               s_pass[NETWIFI_PASS_MAX];
static char               s_ap_ssid[33];   /* 前缀(≤24) + '-' + 4 位十六进制 + '\0' */
static esp_netif_t       *s_ap_netif;
static httpd_handle_t     s_httpd;

/* 把 SSID/密码填进 wifi_config。
 *
 * ⚠ 这里**不能**用 `strncpy(dst, src, sizeof(dst) - 1)`：
 *   · STA 的 wc.sta.ssid 是 uint8_t[32]，**没有 ssid_len 字段**
 *   · 而 SSID 规范允许正好 32 个字符（此时不以 '\0' 结尾）
 * 用 sizeof-1 会把 32 字符的 SSID 静默截成 31 字符 —— 用户能连上
 * 别的设备却连不上自家 WiFi，且现象极难查（没有任何报错）。
 *
 * 正确做法：按源串的实际长度裁到 dst 容量，装满即可（不补 '\0'）。
 * 编译期的 -Wstringop-truncation 就是在提示这件事。
 */
static void wifi_fill_cred(wifi_config_t *wc, const char *ssid, const char *pass)
{
    memset(wc, 0, sizeof(*wc));

    size_t n = strlen(ssid);
    if (n > sizeof(wc->sta.ssid)) n = sizeof(wc->sta.ssid);
    memcpy(wc->sta.ssid, ssid, n);

    n = strlen(pass);
    if (n > sizeof(wc->sta.password)) n = sizeof(wc->sta.password);
    memcpy(wc->sta.password, pass, n);
    /* 密码必须是能以 '\0' 结尾的 C 串（WPA2 最长 64 字符 = 数组容量），
     * 所以容量满时保留最后一个字节给 '\0'。 */
    if (n >= sizeof(wc->sta.password)) {
        wc->sta.password[sizeof(wc->sta.password) - 1] = '\0';
    }
}


/* 扫描结果缓存：务必在**开 AP 之前**扫好。
 * 配网时不缓存、直接在 HTTP 处理函数里 esp_wifi_scan_start(true)，会让 AP 跳信道，
 * 手机刚关联上就可能被踢掉，页面加载失败——这是 SoftAP+扫描 同芯片的固有冲突。 */
static netwifi_ap_t       s_scan_cache[NETWIFI_SCAN_MAX];
/* DHCP option 114（RFC 8910 captive portal URI）：esp_netif 只存指针不拷贝，
 * 必须用静态存储，且在整个 DHCP 服务生命周期内有效 */
static char               s_portal_uri[40];
static int                s_scan_n = -1;

static void prov_stop_later(void *arg);

/* ---------------- 配对码 ----------------
 * 热点保持开放（开放网络才会触发手机自动弹出配网页），改用 4 位配对码保护「提交」：
 *   · 每次开启热点生成一个新码，只在本次配网期间有效，不写 NVS
 *   · 配网页必须填对码才会写入 WiFi / 开机 MAC
 *   · 连续错 PAIR_MAX_WRONG 次或超过 PAIR_LIFETIME_US 无人连上 → 换码
 *   · 配对码不是 WiFi 密码：4 位数字当 WPA2 密钥分钟级就能穷举，起不到保护作用 */
#define PAIR_LIFETIME_US   (5u * 60u * 1000000u)   /* 5 分钟没人连上就换码 */
#define PAIR_MAX_WRONG     5                        /* 连错 5 次换码 */
#define PAIR_LOCK_US       (60u * 1000000u)         /* 锁定期间拒绝所有提交 */

static char             s_pair_code[5];    /* "1234" + '\0'；空串 = 当前没有配对码 */
static int              s_pair_wrong;      /* 连续输错次数 */
static int64_t          s_pair_born_us;    /* 本码生成时刻 */
static bool             s_pair_lock;       /* 锁定中：拒绝提交，倒计时结束后自动换码 */
static int64_t          s_pair_lock_us;
static netwifi_pair_status_t s_pair_status;   /* 定义见 netwifi.h */
static esp_timer_handle_t s_pair_timer;    /* 周期检查：超时换码 / 解除锁定 */

static void pair_rotate(const char *why);
static void pair_check_cb(void *arg);
static bool pair_verify(const char *code);

/* 生成新码并重置计时。只在配网期间调用；配网没开时 s_pair_code 保持为空。 */
static void pair_rotate(const char *why)
{
    if (!s_prov) { s_pair_code[0] = '\0'; return; }
    snprintf(s_pair_code, sizeof(s_pair_code), "%04u", (unsigned)(esp_random() % 10000u));
    s_pair_wrong    = 0;
    s_pair_born_us  = esp_timer_get_time();
    s_pair_lock     = false;
    ESP_LOGI(TAG, "配对码已更新（%s）", why);
}

static void pair_check_cb(void *arg)
{
    (void)arg;
    if (!s_prov) return;
    int64_t now = esp_timer_get_time();
    bool expired = (now - s_pair_born_us) >= (int64_t)PAIR_LIFETIME_US;
    if (s_pair_lock) {
        if (now - s_pair_lock_us >= (int64_t)PAIR_LOCK_US) {
            s_pair_lock = false;
            pair_rotate("锁定结束");
            s_pair_status = NETWIFI_PAIR_ROTATED;
        }
        return;
    }
    if (expired) {
        pair_rotate("超时");
        s_pair_status = NETWIFI_PAIR_ROTATED;
    }
}

static void scan_refresh(void)
{
    s_scan_n = netwifi_scan(s_scan_cache, NETWIFI_SCAN_MAX, 3000);
    ESP_LOGI(TAG, "已扫描到 %d 个 AP（配网页直接用这份缓存）", s_scan_n < 0 ? 0 : s_scan_n);
}

/**
 * 启动配网时异步扫一次。
 *
 * 不能在 netwifi_start_provisioning() 里同步扫：netwifi_init() 就在 UI 创建之前调用，
 * 一次主动扫描要 2~3 秒，首机会先黑屏这么久。也不能在 HTTP 处理函数里扫：
 * 那会让 AP 跳信道，已经连上的手机可能被踢掉。
 * 折中：AP 起来后过 300ms 在独立任务里扫，此时还没有客户端连上，跳信道无副作用；
 * 页面在扫描完成前就报"未扫描到网络，可点重新扫描"。
 */
static void prov_scan_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(300));
    if (s_prov) scan_refresh();
    vTaskDelete(NULL);
}

/* ---------------- 配网 AP 名：由 WiFi STA MAC 派生 ---------------- */

const char *netwifi_get_ap_ssid(void)
{
    if (s_ap_ssid[0] == '\0') {
        uint8_t mac[6] = { 0 };
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
            /* eFuse 读失败也要保证配网页可用；0000 是明显的异常值，便于排查 */
            snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-0000", CONFIG_NETWIFI_AP_SSID);
            ESP_LOGW(TAG, "读取 WiFi STA MAC 失败，AP 名回退为 %s", s_ap_ssid);
        } else {
            /* 取 MAC 后两字节，例如 ...:3F:2A -> USBHub-3F2A */
            snprintf(s_ap_ssid, sizeof(s_ap_ssid), "%s-%02X%02X",
                     CONFIG_NETWIFI_AP_SSID, (unsigned)mac[4], (unsigned)mac[5]);
        }
    }
    return s_ap_ssid;
}

/* ---------------- 凭据：NVS 优先，回退 Kconfig ---------------- */
static void cred_fallback(void)
{
    const char *ssid = CONFIG_NETWIFI_SSID;
    if (ssid[0] == '\0' || strcmp(ssid, "YOUR_SSID") == 0) {
        s_ssid[0] = '\0';
        s_pass[0] = '\0';
        s_has_cred = false;
        return;
    }
    /* 统一用 snprintf：自带边界 + 自带 '\0'，比 strncpy 少一个"补零"步骤，
     * 也不会在 -O2 下触发 -Wstringop-truncation。截断是预期行为（长度已在
     * 上游校验过），snprintf 把语义写清楚。 */
    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    snprintf(s_pass, sizeof(s_pass), "%s", CONFIG_NETWIFI_PASSWORD);
    s_has_cred = true;
}

static void cred_load(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        cred_fallback();
        return;
    }
    size_t n = sizeof(s_ssid);
    if (nvs_get_str(h, "ssid", s_ssid, &n) != ESP_OK || s_ssid[0] == '\0') {
        cred_fallback();
    } else {
        n = sizeof(s_pass);
        if (nvs_get_str(h, "pass", s_pass, &n) != ESP_OK) s_pass[0] = '\0';
        s_has_cred = true;
    }
    nvs_close(h);
}

static esp_err_t cred_save(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_str(h, "ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(h, "pass", pass);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

/* ---------------- WiFi 事件 ---------------- */
static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    (void)arg;
    (void)data;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* 没有凭据时不发起连接，避免反复重试占位 SSID 刷日志；
         * WiFi 驱动仍然起着，配网页可以随时扫描。 */
        if (s_has_cred) esp_wifi_connect();

    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_evt, NETWIFI_READY_BIT);
        if (!s_has_cred) return;
        const int max = CONFIG_NETWIFI_MAX_RETRY;
        if (max == 0 || s_retry < max) {
            s_retry++;
            ESP_LOGW(TAG, "WiFi 断开，第 %d 次重连", s_retry);
            esp_wifi_connect();
        } else {
            ESP_LOGE(TAG, "重连次数用尽，停止重试");
        }

    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "已拿到 IPv4，OTA 可以联网");
        s_retry = 0;
        xEventGroupSetBits(s_evt, NETWIFI_READY_BIT);
        if (s_prov) {
            /* 刚提交的配网已连上：延迟 1.5s 让手机先收完"已提交"那张页面，再收热点。
             * 不能在事件任务里直接 stop（httpd_stop 可能阻塞），交给一次性任务。 */
            xTaskCreate(prov_stop_later, "prov_stop", 2560, NULL, 3, NULL);
        }

    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        ESP_LOGI(TAG, "手机已接入配网热点");
        /* 有人连上就重新计时：用户正在填表单，这时换码会让他刚看到的码作废 */
        if (s_prov && !s_pair_lock) s_pair_born_us = esp_timer_get_time();
    }
}

/* 配网成功后的收尾：让手机先看到结果页，再撤掉热点 */
static void prov_stop_later(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    if (s_prov) {
        ESP_LOGI(TAG, "配网成功并已联网，自动关闭热点");
        netwifi_stop_provisioning();
    }
    vTaskDelete(NULL);
}

static esp_err_t nvs_init(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    return err;
}

/* ---------------- 初始化 ---------------- */
esp_err_t netwifi_init(void)
{
    /* 启动时固化 AP 名：MAC 只读一次，之后 netwifi_get_ap_ssid() 纯只读，
       避免 UI 任务与配网任务同时首次调用时的写竞争 */
    ESP_LOGI(TAG, "配网 AP 名（由 WiFi STA MAC 派生）：%s", netwifi_get_ap_ssid());

    s_evt = xEventGroupCreate();
    if (!s_evt) return ESP_ERR_NO_MEM;

    esp_err_t err = nvs_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        return err;
    }
    cred_load();

    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t loop_err = esp_event_loop_create_default();
    if (loop_err != ESP_OK && loop_err != ESP_ERR_INVALID_STATE) return loop_err;
    if (!esp_netif_create_default_wifi_sta()) return ESP_FAIL;
    /* AP netif 提前建好（不启动），配网时只需切 APSTA 模式 + 配 AP 参数 */
    s_ap_netif = esp_netif_create_default_wifi_ap();
    if (!s_ap_netif) return ESP_FAIL;

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (s_has_cred) {
        wifi_config_t wc;
        wifi_fill_cred(&wc, s_ssid, s_pass);
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
        ESP_LOGI(TAG, "使用已保存的凭据，SSID=%s", s_ssid);
    } else {
        ESP_LOGW(TAG, "无凭据，WiFi 只初始化不连接；可在设置页进行配网");
    }
    ESP_ERROR_CHECK(esp_wifi_start());

    s_started = true;
    /* 第一次开机不再自动开热点：热点只在用户进入「设置 → WiFi → 打开热点」时开启，
     * 离开该页面即关闭。这样热点不会在用户不知情的情况下一直开着。 */
    return ESP_OK;
}

bool netwifi_is_ready(void)
{
    return s_started && s_evt &&
           (xEventGroupGetBits(s_evt) & NETWIFI_READY_BIT) != 0;
}

int netwifi_level(void)
{
    if (!netwifi_is_ready()) return 0;
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) != ESP_OK) return 3;
    if (ap.rssi > -55) return 4;
    if (ap.rssi > -65) return 3;
    if (ap.rssi > -75) return 2;
    return 1;
}

bool netwifi_wait_ready(uint32_t timeout_ms)
{
    /* 没有凭据时立即返回，避免 OTA 检查任务白等 30 秒 */
    if (!s_started || !s_evt || !s_has_cred) return false;
    EventBits_t b = xEventGroupWaitBits(s_evt, NETWIFI_READY_BIT,
                                        pdFALSE, pdFALSE,
                                        pdMS_TO_TICKS(timeout_ms));
    return (b & NETWIFI_READY_BIT) != 0;
}

/* ---------------- 扫描 ---------------- */
int netwifi_scan(netwifi_ap_t *out, int max, uint32_t timeout_ms)
{
    (void)timeout_ms;   /* esp_wifi_scan_start(block=true) 自身阻塞到扫描结束 */
    if (!s_started || !out || max <= 0) return -1;

    wifi_scan_config_t sc = { .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                              .show_hidden = false };
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return -2;

    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n == 0) return 0;
    if (n > 32) n = 32;

    wifi_ap_record_t *rec = calloc(n, sizeof(wifi_ap_record_t));
    if (!rec) return -3;
    uint16_t got = n;
    esp_err_t err = esp_wifi_scan_get_ap_records(&got, rec);
    if (err != ESP_OK) { free(rec); return -4; }

    /* 按 RSSI 降序（数量很小，冒泡即可） */
    for (int i = 0; i < (int)got - 1; i++) {
        for (int j = i + 1; j < (int)got; j++) {
            if (rec[j].rssi > rec[i].rssi) {
                wifi_ap_record_t t = rec[i]; rec[i] = rec[j]; rec[j] = t;
            }
        }
    }

    int cnt = got < max ? got : max;
    for (int i = 0; i < cnt; i++) {
        /* WiFi 扫描结果的 SSID 最长 32 字节，out[i].ssid 容量与之相同，
         * 用 snprintf 会在 32 字节时截掉最后一个字符 —— 但本字段是**给人看**
         * 的 C 串（用于下拉列表展示与回填），必须留 '\0'，所以这个截断正确。 */
        snprintf(out[i].ssid, sizeof(out[i].ssid), "%s", (const char *)rec[i].ssid);
        out[i].rssi = rec[i].rssi;
        out[i].secured = (rec[i].authmode != WIFI_AUTH_OPEN);
    }
    free(rec);
    return cnt;
}

/* ---------------- 连接 / 忘记 ---------------- */
bool netwifi_has_password(void)
{
    return s_has_cred && s_pass[0] != '\0';
}

esp_err_t netwifi_apply_config(const char *ssid, const char *password)
{
    if (!ssid || ssid[0] == '\0') return ESP_ERR_INVALID_ARG;
    if (strlen(ssid) >= NETWIFI_SSID_MAX) return ESP_ERR_INVALID_SIZE;

    /* password == NULL：保留已有密码（上位机只改 SSID 的场景，cfg 帧里不带 pass）
     * password == ""  ：显式设为开放网络
     * 两者语义必须区分，否则上位机改个 SSID 就把密码抹掉了。 */
    const char *pw;
    if (password != NULL)  pw = password;
    else if (s_has_cred)   pw = s_pass;
    else                   pw = "";
    if (strlen(pw) >= NETWIFI_PASS_MAX) return ESP_ERR_INVALID_SIZE;

    esp_err_t err = cred_save(ssid, pw);
    if (err != ESP_OK) return err;

    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    snprintf(s_pass, sizeof(s_pass), "%s", pw);
    s_has_cred = true;
    s_retry = 0;

    if (!s_started) return ESP_OK;

    wifi_config_t wc;
    wifi_fill_cred(&wc, s_ssid, s_pass);
    err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err != ESP_OK) return err;
    esp_wifi_disconnect();      /* 未连接时返回错误码，忽略即可 */
    return esp_wifi_connect();
}


esp_err_t netwifi_forget(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "ssid");
        nvs_erase_key(h, "pass");
        nvs_commit(h);
        nvs_close(h);
    }
    s_ssid[0] = '\0';
    s_pass[0] = '\0';
    s_has_cred = false;
    xEventGroupClearBits(s_evt, NETWIFI_READY_BIT);
    if (s_started) esp_wifi_disconnect();
    /* 不再自动开热点：配网入口只保留在「设置 → WiFi」里，由用户主动打开。
     * 忘记网络后屏上状态行会显示「还没设置网络」，引导用户去设置页。 */
    return ESP_OK;
}

const char *netwifi_get_ssid(void)
{
    return s_ssid;
}

const char *netwifi_state_str(void)
{
    /* 48 字节装不下"等待手机设置 · "（UTF-8 约 21 B）+ 最长 32 字节 AP SSID。
     * -Og 不检查，-O2 的 -Wformat-truncation 直接报 region size 26。
     * 96 = 21 + 32 + 余量，够用且不浪费。 */
    static char buf[96];
    if (s_prov) {
        snprintf(buf, sizeof(buf), "等待手机设置 · %s", netwifi_get_ap_ssid());
        return buf;
    }
    if (netwifi_is_ready()) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            snprintf(buf, sizeof(buf), "已连接 · %s",
                     ap.rssi > -55 ? "信号好" : (ap.rssi > -68 ? "信号一般" : "信号较弱"));
        } else {
            snprintf(buf, sizeof(buf), "已连接");
        }
        return buf;
    }
    if (s_has_cred) return "连接中…";
    return "还没设置网络";
}

/* ---------------- SoftAP + HTTP 配网页 ---------------- */
static void url_decode(char *s)
{
    char *d = s;
    while (*s) {
        if (*s == '+') { *d++ = ' '; s++; }
        else if (*s == '%' && s[1] && s[2]) {
            char hex[3] = { s[1], s[2], '\0' };
            *d++ = (char)strtol(hex, NULL, 16);
            s += 3;
        } else { *d++ = *s++; }
    }
    *d = '\0';
}

static void form_get(const char *body, const char *key, char *out, size_t cap)
{
    char pat[24];
    snprintf(pat, sizeof(pat), "%s=", key);
    const char *p = strstr(body, pat);
    if (!p) return;
    p += strlen(pat);
    size_t n = 0;
    while (*p && *p != '&' && n + 1 < cap) out[n++] = *p++;
    out[n] = '\0';
    url_decode(out);
}

/* ---------------- 配网页（视觉与 LVGL 界面同一套 token） ----------------
 * 配色/圆角/字号全部对齐 sim/main.c 里的 C_BG / C_CARD / C_LINE / C_T1~T3 / C_LINK，
 * 以及「选择网络」页的行样式（选中行 bg #17222E + 描边 #33566F + 文字 #9CCBF0）。
 * 约束：CNA（iOS 强制门户浏览器）离线渲染，所以**不引外部字体/图片**，
 * 选中态用纯 CSS（:has / 相邻兄弟选择器），不依赖 JS。
 */
static const char PAGE_CSS[] =
    "<!doctype html><html lang=zh-CN><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1,viewport-fit=cover'>"
    "<meta name=format-detection content='telephone=no'>"
    "<title>USBHub 设置</title><style>"
    ":root{--bg:#f5f6f8;--card:#ffffff;--line:#eceef2;--t1:#202124;--t2:#5f6670;--t3:#9299a2;"
    "--link:#ff6a00;--linkbd:#ffc9a3;--linkbg:#fff3ea;--green:#00a870;--selbg:#fff1e6;"
    "--rowbd:#f0f2f5;--off:#d9dde3;--err:#d93a36;--errbg:#fff1f0;--errbd:#ffd0cc}"
    "*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}"
    "body{margin:0;background:var(--bg);color:var(--t1);padding:18px 14px 26px;"
    "font:14px/1.55 -apple-system,'Segoe UI','PingFang SC','Microsoft YaHei',system-ui,sans-serif;"
    "max-width:520px;margin:0 auto;-webkit-text-size-adjust:100%}"
    ".hd{display:flex;align-items:center;justify-content:space-between;gap:10px;margin:0 2px 16px}"
    ".hd h1{margin:0;font-size:20px;font-weight:650;letter-spacing:.2px;color:#1c1f23}"
    ".hd h1:before{content:'';display:inline-block;width:9px;height:9px;border-radius:50%;"
    "background:#ff6a00;margin-right:9px;vertical-align:middle;box-shadow:0 0 0 5px #fff1e6}"
    ".hd span{font-size:12px;color:var(--t3);flex:none;max-width:48%;overflow:hidden;"
    "text-overflow:ellipsis;white-space:nowrap}"
    ".card{background:var(--card);border:1px solid var(--line);border-radius:14px;"
    "padding:2px 12px;margin:0 0 12px;box-shadow:0 2px 10px rgba(31,35,41,.025)}"
    ".row{display:flex;align-items:center;gap:10px;padding:13px 2px;"
    "border-bottom:1px solid var(--rowbd);cursor:pointer;border-radius:8px}"
    ".row:last-of-type{border-bottom:0}"
    ".row input{position:absolute;opacity:0;pointer-events:none}"
    ".row .nm{flex:1;font-size:14px;color:var(--t1);overflow:hidden;"
    "text-overflow:ellipsis;white-space:nowrap}"
    ".row .sec{font-size:12px;color:var(--t3);flex:none}"
    ".row .sig{font-size:12px;color:var(--t3);flex:none;min-width:56px;text-align:right}"
    ".bars{display:flex;align-items:flex-end;gap:2px;height:12px;flex:none}"
    ".bars i{width:3px;background:var(--off);border-radius:1px;display:block}"
    ".bars i:nth-child(1){height:4px}.bars i:nth-child(2){height:6px}"
    ".bars i:nth-child(3){height:9px}.bars i:nth-child(4){height:12px}"
    ".bars i.on{background:var(--green)}"
    ".row:has(input:checked){background:var(--selbg);border-color:var(--linkbd);"
    "margin:2px -6px;padding-left:8px;padding-right:8px}"
    ".row:has(input:checked) .nm{color:var(--link)}"
    ".listhd{padding:10px 2px 2px;font-size:12px;color:var(--t3)}"
    ".fld{display:block;padding:11px 2px;border-top:1px solid var(--rowbd)}"
    ".fld:first-of-type{border-top:0}"
    ".fld .lb{display:block;font-size:12px;color:var(--t2);margin:0 0 6px}"
    ".fld input{width:100%;padding:10px 12px;border-radius:9px;background:#fafbfc;"
    "border:1px solid #e2e6eb;color:var(--t1);font-size:15px;font-family:inherit;outline:none}"
    ".fld input:focus{border-color:#ffb47e;background:#fff;box-shadow:0 0 0 3px rgba(255,106,0,.08)}"
    ".fld input::placeholder{color:#b6bcc4}"
    ".tip{margin:5px 2px 0;font-size:12px;color:var(--t3);line-height:1.55}"
    ".btn{display:block;width:100%;padding:13px;margin:2px 0 10px;border:1px solid #ff6a00;"
    "border-radius:10px;background:#ff6a00;color:#fff;font-size:15px;text-align:center;"
    "font-family:inherit;font-weight:600;cursor:pointer;box-shadow:0 5px 14px rgba(255,106,0,.18)}"
    ".btn:active{background:#f25f00}"
    "a{color:var(--link);text-decoration:none}"
    ".ft{margin:14px 2px 0;font-size:12px;color:var(--t3);line-height:1.6}"
    ".badge{display:inline-block;padding:2px 8px;border-radius:9px;font-size:12px;"
    "background:#eefaf6;border:1px solid #c8eadf;color:#008f60}"
    ".err{background:var(--errbg);border:1px solid var(--errbd);color:var(--err);"
    "border-radius:10px;padding:10px 12px;font-size:13px;margin:0 0 12px}"
    "ul.ov{margin:0;padding-left:18px}ul.ov li{font-size:13px;color:var(--t2);margin:6px 0}"
    "</style></head><body>";

/* 列表卡结束 + 表单字段 + 提交按钮 + 页脚 */
static const char PAGE_FORM_TAIL[] =
    "</div>"
    "<div class=card>"
    "<label class=fld><span class=lb>WiFi 密码（没有密码就留空）</span>"
    "<input name=pass type=password autocomplete=new-password spellcheck=false "
    "placeholder='至少 8 位'></label>"
    "</div>"
    "<button class=btn type=submit>保存并连接</button>"
    "</form>"
    "<div class=ft><a href=/menu>返回菜单</a>　·　<a href=/rescan>重新查找</a>"
    "<br>保存后设备会自动连接这个 WiFi，热点随后关闭</div>"
    "</body></html>";

/* ---------------- 配网页（视觉与 LVGL 界面同一套 token） ---------------- */


/* HTML 转义：SSID 里可能带 & < > " '，不转义会打断页面结构（也是注入面） */
static void html_esc(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (const char *p = in; *p && o + 7 < cap; p++) {
        const char *rep = NULL;
        switch (*p) {
        case '&':  rep = "&amp;";  break;
        case '<':  rep = "&lt;";   break;
        case '>':  rep = "&gt;";   break;
        case '"':  rep = "&quot;"; break;
        case '\'': rep = "&#39;";  break;
        default: break;
        }
        if (rep) {
            size_t l = strlen(rep);
            memcpy(out + o, rep, l);
            o += l;
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}

/* 页面比 4KB 大，改成块式发送：不再用一个巨大的栈缓冲一次性 snprintf，
 * 也不会踩到 httpd 的栈上限（原来 body[4096] 就贴着 4KB 栈）。 */
static esp_err_t prov_send(httpd_req_t *req, const char *s)
{
    return httpd_resp_send_chunk(req, s, strlen(s));
}

static esp_err_t prov_sendf(httpd_req_t *req, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return ESP_FAIL;
    if (n >= (int)sizeof(buf)) n = (int)sizeof(buf) - 1;   /* 截断也要发出去，不返回错误 */
    return httpd_resp_send_chunk(req, buf, (size_t)n);
}

static void prov_begin(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

static void prov_redirect(httpd_req_t *req, const char *loc)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", loc);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, NULL, 0);
}

/* 配对成功后会下发 HttpOnly 的 hub_pair=<当前配对码> Cookie。
 * 码每 5 分钟轮换，旧 Cookie 立即失效；所有配置页和提交接口都先查这个。 */
static bool prov_authed(httpd_req_t *req)
{
    char cookie[192];
    if (httpd_req_get_hdr_value_str(req, "Cookie", cookie, sizeof(cookie)) != ESP_OK)
        return false;
    const char *p = cookie;
    while (*p) {
        while (*p == ' ' || *p == ';') p++;
        if (strncmp(p, "hub_pair=", 9) == 0) {
            const char *v = p + 9;
            size_t n = 0;
            while (v[n] && v[n] != ';') n++;
            return n == 4 && strncmp(v, s_pair_code, 4) == 0;
        }
        while (*p && *p != ';') p++;
    }
    return false;
}

static bool prov_require_auth(httpd_req_t *req)
{
    if (prov_authed(req)) return true;
    prov_redirect(req, "/");
    return false;
}

static esp_err_t prov_get(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    /* 用启动配网时异步扫好的缓存，避免在 HTTP 处理里扫描把 AP 信道打飘 */
    const netwifi_ap_t *aps = s_scan_cache;
    int n = s_scan_n;

    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>设置 WiFi</h1><span>%s</span></div>",
               netwifi_get_ap_ssid());
    prov_send(req, "<form method=post action=/connect>");
    prov_send(req, "<div class=listhd>点一行，选择要连接的 WiFi</div>");
    prov_send(req, "<div class=card>");

    if (n <= 0) {
        /* 扫描还没回来 / 一个都没扫到：只提示，SSID 用下面的手动输入框 */
        prov_sendf(req, "<div class=row><span class=nm>%s</span></div>",
                   s_scan_n < 0 ? "正在查找附近的 WiFi…" : "没有找到 WiFi");
    } else {
        for (int i = 0; i < n && i < NETWIFI_SCAN_MAX; i++) {
            /* SSID 最长 32 字节，转义后最坏 32*5 + 1；给 192 足够 */
            char ssid_e[192];
            html_esc(aps[i].ssid, ssid_e, sizeof(ssid_e));

            /* 与设备屏一致：> -55 四格、> -68 三格、其余两格 */
            int lv = (aps[i].rssi > -55) ? 4 : (aps[i].rssi > -68) ? 3 : 2;
            char bars[80];
            int bl = 0;
            for (int b = 0; b < 4; b++) {
                bl += snprintf(bars + bl, sizeof(bars) - (size_t)bl,
                               b < lv ? "<i class=on></i>" : "<i></i>");
            }
            prov_sendf(req,
                "<label class=row><input type=radio name=ssid value=\"%s\"%s>"
                "<span class=nm>%s</span><span class=sec>%s</span>"
                "<span class=bars>%s</span><span class=sig>%s</span></label>",
                ssid_e, i == 0 ? " checked" : "", ssid_e,
                aps[i].secured ? "需要密码" : "无密码", bars,
                lv >= 4 ? "信号很好" : (lv == 3 ? "信号一般" : "信号较弱"));
        }
    }

    /* 列表里没有时手输（开放 SSID、隐藏 SSID 都要能配） */
    prov_send(req,
        "<label class=fld><span class=lb>找不到？手动输入 WiFi 名称</span>"
        "<input name=ssid_manual maxlength=32 spellcheck=false "
        "autocomplete=off placeholder='（可选）'></label>");
    prov_send(req, PAGE_FORM_TAIL);
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* 统一的提示页（错误/结果复用同一套视觉） */
static esp_err_t prov_page_msg(httpd_req_t *req, const char *title,
                               const char *cls, const char *body_html)
{
    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>%s</h1><span>%s</span></div>",
               title, netwifi_get_ap_ssid());
    prov_sendf(req, "<div class=%s>%s</div>", cls, body_html);
    prov_send(req, "<div class=ft><a href=/>返回设置页</a></div></body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

/* ---------------- 配对码入口 / 菜单 / MAC ---------------- */

static esp_err_t prov_pair_get(httpd_req_t *req)
{
    if (prov_authed(req)) { prov_redirect(req, "/menu"); return ESP_OK; }
    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>输入配对码</h1><span>%s</span></div>",
               netwifi_get_ap_ssid());
    prov_send(req,
        "<p class=tip>请输入设备屏幕上的 4 位配对码。验证后可以设置 WiFi、天气数据源或电脑 MAC。</p>"
        "<form method=post action=/pair><div class=card>"
        "<label class=fld><span class=lb>4 位配对码</span>"
        "<input name=code inputmode=numeric maxlength=4 autocomplete=off "
        "placeholder='例如 0347'></label></div>"
        "<button class=btn type=submit>验证配对码</button></form>"
        "<div class=ft>配对码每 5 分钟更新，验证前不会显示任何配置内容。</div>"
        "</body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t prov_pair_post(httpd_req_t *req)
{
    char buf[128];
    char code[8] = { 0 };
    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) return ESP_FAIL;
        got += r;
    }
    buf[got] = '\0';
    form_get(buf, "code", code, sizeof(code));
    if (!pair_verify(code)) {
        bool locked = (s_pair_status == NETWIFI_PAIR_LOCKED);
        return prov_page_msg(req, locked ? "输错次数太多" : "配对码不对", "err",
                             locked
                             ? "请等 1 分钟后再试，届时设备屏幕会显示新的 4 位数字。"
                               "<br><a href=/>重新输入</a>"
                             : "请核对设备屏幕上的 4 位数字。"
                               "<br><a href=/>重新输入</a>");
    }
    char ck[96];
    snprintf(ck, sizeof(ck),
             "hub_pair=%s; Path=/; Max-Age=300; HttpOnly; SameSite=Strict", s_pair_code);
    httpd_resp_set_hdr(req, "Set-Cookie", ck);
    prov_redirect(req, "/menu");
    return ESP_OK;
}

static esp_err_t prov_menu_get(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>USBHub 设置</h1><span>%s</span></div>",
               netwifi_get_ap_ssid());
    prov_send(req, "<p class=tip>配对码已验证，请选择要设置的内容。</p>");
    prov_send(req, "<a class=btn href=/wifi>设置 WiFi</a>");
    prov_send(req, "<a class=btn href=/weather>设置天气数据源</a>");
    prov_send(req, "<a class=btn href=/mac>设置电脑 MAC</a>");
    prov_send(req, "<div class=ft>所有配置提交都会再次检查配对会话；"
                   "配对码过期或设备停止配网后需要重新输入。</div>"
                   "</body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t prov_mac_get(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>设置电脑 MAC</h1><span>%s</span></div>",
               netwifi_get_ap_ssid());
    char mac_e[96] = { 0 };
    if (wol_has_target()) html_esc(wol_target_str(), mac_e, sizeof(mac_e));
    prov_send(req,
        "<p class=tip>用于 wake-on-lan。请输入要开机电脑的网卡地址。</p>"
        "<form method=post action=/mac><div class=card>"
        "<label class=fld><span class=lb>电脑网卡地址</span>"
        "<input name=mac maxlength=17 spellcheck=false placeholder='AA:BB:CC:DD:EE:FF'></label></div>");
    prov_sendf(req,
        "<div class=tip>当前：%s</div>", mac_e[0] ? mac_e : "未设置");
    prov_send(req, "<button class=btn type=submit>保存 MAC</button></form>"
                   "<div class=ft><a href=/menu>返回菜单</a></div></body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t prov_mac_post(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    char buf[128];
    char mac_s[20] = { 0 };
    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) return ESP_FAIL;
        got += r;
    }
    buf[got] = '\0';
    form_get(buf, "mac", mac_s, sizeof(mac_s));
    if (!mac_s[0]) return prov_page_msg(req, "还没填写", "err",
                                         "请输入 MAC 地址。<br><a href=/mac>返回修改</a>");
    uint8_t m[WOL_MAC_LEN];
    if (wol_parse_mac(mac_s, m) != ESP_OK || wol_set_target(m) != ESP_OK) {
        return prov_page_msg(req, "格式不对", "err",
                             "网卡地址要写成 <b>AA:BB:CC:DD:EE:FF</b> 这样的 12 位。"
                             "<br><a href=/mac>返回修改</a>");
    }
    char target[64];
    html_esc(wol_target_str(), target, sizeof(target));
    char body[192];
    snprintf(body, sizeof(body), "电脑网卡地址已设为 <b>%s</b>。<br>"
             "<a href=/mac>继续查看</a>　·　<a href=/menu>返回菜单</a>", target);
    return prov_page_msg(req, "已保存", "badge", body);
}

/* ---------------- 天气 API 凭据配置页 ----------------
 * 单独一页（/weather），不塞进 WiFi 表单：两者用途不同，混在一起容易误提交。
 *
 * key 在这一页**完整显示**（用户要核对粘贴的字符串对不对），
 * 但屏上和上位机上报一律只给 wcfg_*_masked() 的脱敏串。
 */
static esp_err_t prov_weather_get(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>天气数据源</h1><span>%s</span></div>",
               netwifi_get_ap_ssid());

    /* 表单必须在这里开：漏掉 <form> 会导致 </form> 成为孤儿标签、提交按钮完全失效
     * （点保存没有任何反应，但页面看不出问题）。 */
    prov_send(req, "<form method=post action=/weather>");
    prov_send(req, "<div class=card>");
    prov_send(req,
        "<div class=listhd>在 apihz.cn 注册后可拿到用户 ID 与秘钥。<br>"
        "天气与 IP 定位都靠它，填错会显示「数据源未配置」。</div>");

    /* 当前状态：完整显示，方便核对（value 属性里已 HTML 转义） */
    char id_e[WCFG_ID_MAX * 6]   = { 0 };
    char key_e[WCFG_KEY_MAX * 6] = { 0 };
    html_esc(wcfg_id(),  id_e,  sizeof(id_e));
    html_esc(wcfg_key(), key_e, sizeof(key_e));

    prov_sendf(req,
        "<label class=fld><span class=lb>用户 ID（8 位数字）</span>"
        "<input name=api_id maxlength=8 inputmode=numeric spellcheck=false "
        "autocomplete=off placeholder='例 10000000' value=\"%s\"></label>",
        id_e);
    prov_sendf(req,
        "<label class=fld><span class=lb>通讯秘钥</span>"
        "<input name=api_key maxlength=32 spellcheck=false "
        "autocomplete=off placeholder='例 15he5h15ty854j5sr152hs2' value=\"%s\"></label>",
        key_e);

    /* 留空提交 = 清除配置，这点要写在页面上，否则用户不知道怎么删 */
    prov_send(req,
        "<div class=tip>两个都留空后保存，即清除配置（天气功能会关闭）。</div>");

    prov_send(req, "</div>");
    prov_send(req, "<button class=btn type=submit>保存</button>");
    prov_send(req, "</form>");
    prov_send(req, "<div class=ft><a href=/menu>返回菜单</a></div></body></html>");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t prov_weather_post(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    char buf[256];
    char id[WCFG_ID_MAX]   = { 0 };
    char key[WCFG_KEY_MAX] = { 0 };

    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) return ESP_FAIL;
        got += r;
    }
    buf[got] = '\0';

    form_get(buf, "api_id",  id,  sizeof(id));
    form_get(buf, "api_key", key, sizeof(key));

    wcfg_result_t res = wcfg_set(id, key);

    if (res == WCFG_OK) {
        return prov_page_msg(req, "已保存", "badge",
                             id[0]
                             ? "天气数据源已配置，设备会在联网后自动拉取。"
                               "<br><a href=/weather>返回查看</a>"
                             : "配置已清除，天气功能将显示「未配置」。"
                               "<br><a href=/weather>返回查看</a>");
    }
    /* 校验失败：把具体原因写给用户，不要只说"保存失败" */
    char body[192];
    snprintf(body, sizeof(body),
             "%s<br><a href=/weather>返回修改</a>", wcfg_result_str(res));
    return prov_page_msg(req, "格式不对", "err", body);
}

static esp_err_t prov_post(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    char buf[512];   /* 中文 SSID/密码经 URL 编码膨胀约 3 倍，256 字节不够 */
    int total = req->content_len;
    if (total <= 0 || total >= (int)sizeof(buf)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad body");
        return ESP_FAIL;
    }
    int got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, buf + got, total - got);
        if (r <= 0) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "recv");
            return ESP_FAIL;
        }
        got += r;
    }
    buf[got] = '\0';

    char ssid[NETWIFI_SSID_MAX] = { 0 };
    char ssid_manual[NETWIFI_SSID_MAX] = { 0 };
    char pass[NETWIFI_PASS_MAX] = { 0 };
    form_get(buf, "ssid", ssid, sizeof(ssid));
    form_get(buf, "ssid_manual", ssid_manual, sizeof(ssid_manual));
    form_get(buf, "pass", pass, sizeof(pass));

    /* 手输优先：用户既然自己填了，就说明列表里的选择不是他要的 */
    if (ssid_manual[0]) {
        snprintf(ssid, sizeof(ssid), "%s", ssid_manual);
    }

    if (ssid[0] == '\0') {
        return prov_page_msg(req, "还没选 WiFi", "err",
                             "既没有点选列表里的 WiFi，也没有填名称。"
                             "请<a href=/wifi>返回</a>重新选一次。");
    }

    esp_err_t err = netwifi_apply_config(ssid, pass);

    char ssid_e[192];
    html_esc(ssid, ssid_e, sizeof(ssid_e));

    prov_begin(req);
    prov_send(req, PAGE_CSS);
    prov_sendf(req, "<div class=hd><h1>%s</h1><span>%s</span></div>",
               err == ESP_OK ? "设置成功" : "保存失败", netwifi_get_ap_ssid());

    if (err == ESP_OK) {
        prov_send(req, "<div class=card>");
        prov_sendf(req, "<div class=row><span class=nm>要连接的 WiFi</span>"
                        "<span class=sec>%s</span></div>", ssid_e);
        prov_sendf(req, "<div class=row><span class=nm>状态</span>"
                        "<span class=sec><span class=badge>已保存</span></span></div>");
        prov_send(req, "</div>");
        prov_send(req,
            "<p class=tip>设备正在连接这个 WiFi，连上后<b>热点会自动关闭</b>，"
            "此页面稍后断开是正常现象。</p>");
        prov_send(req, "<div class=ft><a href=/menu>返回菜单</a></div>");
        prov_send(req, "</body></html>");
    } else {
        ESP_LOGE(TAG, "保存配置失败: %s", esp_err_to_name(err));   /* 代码给日志，人话给用户 */
        prov_send(req, "<div class=err>保存失败，请再点一次。若反复失败，请重启设备后重试。</div>");
        prov_send(req, "<div class=ft><a href=/wifi>返回重试</a></div>");
        prov_send(req, "</body></html>");
    }
    return httpd_resp_send_chunk(req, NULL, 0);
}

/**
 * 「重新扫描」：配网页上的手动刷新。
 * 注意：AP 已启用时扫描会让 AP 短暂跳信道，已关联的手机可能闪断——
 * 这是同芯片 SoftAP + 扫描的固有代价，所以只在用户主动点击时做。
 */
static esp_err_t prov_rescan(httpd_req_t *req)
{
    if (!prov_require_auth(req)) return ESP_OK;
    scan_refresh();
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/wifi");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

esp_err_t netwifi_start_provisioning(void)
{
    if (!s_started) return ESP_ERR_INVALID_STATE;
    if (s_prov) return ESP_OK;

    /* ① 扫描交给异步任务（见 prov_scan_task 注释），这里不能阻塞 */

    /* ② 切 APSTA 并配置热点。默认 IP 192.168.4.1 / 24，DHCP 由 lwIP 自带 */
    wifi_config_t ap = { 0 };
    /* AP 配置**有** ssid_len 字段，所以这里比 STA 好办：
     * 拷满数组再显式给长度，不依赖 '\0' 结尾，不会像 STA 那样被截断。
     * 用 sizeof-1 的老写法会把 32 字符的 SSID 砍成 31。 */
    {
        const char *ssid = netwifi_get_ap_ssid();
        size_t n = strlen(ssid);
        if (n > sizeof(ap.ap.ssid)) n = sizeof(ap.ap.ssid);
        memcpy(ap.ap.ssid, ssid, n);
        ap.ap.ssid_len = (uint8_t)n;
    }
    ap.ap.channel = 1;
    ap.ap.max_connection = 2;
    ap.ap.authmode = WIFI_AUTH_OPEN;

    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) return err;
    err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err != ESP_OK) return err;

    /* ③ 把 DHCP 下发的 DNS（option 6）指到 AP 自己，否则客户端根本不会来问我们 */
    esp_netif_ip_info_t ip_info = { 0 };
    err = esp_netif_get_ip_info(s_ap_netif, &ip_info);
    if (err != ESP_OK || ip_info.ip.addr == 0) {
        ESP_LOGE(TAG, "取 AP IP 失败（%s），DNS 劫持无法启动", esp_err_to_name(err));
        return err == ESP_OK ? ESP_FAIL : err;
    }
    esp_netif_dns_info_t dns = { 0 };
    dns.ip.type            = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = ip_info.ip.addr;
    snprintf(s_portal_uri, sizeof(s_portal_uri), "http://" IPSTR "/", IP2STR(&ip_info.ip));

    /* set_dns_info 在带 DHCP 服务器的 netif 上会转成 dhcps 的 DNS(option 6)，
     * 但必须在 dhcps 停止状态下改，改完再启动（否则返回 ALREADY_STARTED） */
    esp_netif_dhcps_stop(s_ap_netif);
    err = esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置 DHCP 下发的 DNS 失败: %s（客户端可能解析不到门户）",
                 esp_err_to_name(err));
    }
    /* RFC 8910：Windows 10+ / 部分 Android 会直接用这个 URI 打开配网页 */
    err = esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI,
                                 s_portal_uri, strlen(s_portal_uri) + 1);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置 option 114 失败: %s（不影响 302 兜底）", esp_err_to_name(err));
    }
    esp_netif_dhcps_start(s_ap_netif);

    /* ④ HTTP 服务器：强制门户会同时被系统探测和浏览器打到，连接数比普通场景多 */
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port     = 80;
    cfg.uri_match_fn    = httpd_uri_match_wildcard;
    /* 默认 8 不够：探测路径 + 配网页 + 兜底。
     * 2026-12-06：新增 /weather 天气凭据页后占用到 16（正好顶满上限），
     * handler 满额时 httpd_register_uri_handler 会静默返回 ESP_ERR_HTTPD_HANDLERS_FULL，
     * 表现为"新页面 404 但没有任何错误日志"。提到 20 留出余量。 */
    cfg.max_uri_handlers = 24;
    cfg.lru_purge_enable = true;   /* 连满时踢最久未用的，避免 CNA 多开把 socket 占死 */
    cfg.stack_size      = 8192;    /* prov_get 里有 4KB 页面缓冲，默认 4KB 栈会顶穿 */
    err = httpd_start(&s_httpd, &cfg);
    if (err != ESP_OK) return err;

    /* ⑤ 配网页：先输入配对码；验证后菜单才可进入 WiFi/天气/MAC。 */
    httpd_uri_t root = { .uri = "/", .method = HTTP_GET,
                         .handler = prov_pair_get, .user_ctx = NULL };
    httpd_uri_t pair = { .uri = "/pair", .method = HTTP_POST,
                         .handler = prov_pair_post, .user_ctx = NULL };
    httpd_uri_t menu = { .uri = "/menu", .method = HTTP_GET,
                         .handler = prov_menu_get, .user_ctx = NULL };
    httpd_uri_t wifi = { .uri = "/wifi", .method = HTTP_GET,
                         .handler = prov_get, .user_ctx = NULL };
    httpd_uri_t conn = { .uri = "/connect", .method = HTTP_POST,
                         .handler = prov_post, .user_ctx = NULL };
    httpd_uri_t rescan = { .uri = "/rescan", .method = HTTP_GET,
                           .handler = prov_rescan, .user_ctx = NULL };
    /* 天气数据源配置：单独一页，读写 apihz 凭据（NVS 持久化） */
    httpd_uri_t wget = { .uri = "/weather", .method = HTTP_GET,
                         .handler = prov_weather_get, .user_ctx = NULL };
    httpd_uri_t wpost = { .uri = "/weather", .method = HTTP_POST,
                          .handler = prov_weather_post, .user_ctx = NULL };
    httpd_uri_t mget = { .uri = "/mac", .method = HTTP_GET,
                         .handler = prov_mac_get, .user_ctx = NULL };
    httpd_uri_t mpost = { .uri = "/mac", .method = HTTP_POST,
                          .handler = prov_mac_post, .user_ctx = NULL };
    httpd_register_uri_handler(s_httpd, &root);
    httpd_register_uri_handler(s_httpd, &pair);
    httpd_register_uri_handler(s_httpd, &menu);
    httpd_register_uri_handler(s_httpd, &wifi);
    httpd_register_uri_handler(s_httpd, &conn);
    httpd_register_uri_handler(s_httpd, &rescan);
    httpd_register_uri_handler(s_httpd, &wget);
    httpd_register_uri_handler(s_httpd, &wpost);
    httpd_register_uri_handler(s_httpd, &mget);
    httpd_register_uri_handler(s_httpd, &mpost);

    /* ⑥ 各系统的连通性探测路径：一律 302 到配网页，系统才会自动弹浏览器。
     *    顺序有意义：显式路径先注册，末尾的通配路径必须最后注册（httpd 按注册顺序匹配）。 */
    static const char *probe_uris[] = {
        "/generate_204",              /* Android */
        "/gen_204",                   /* Android（www.google.com/gen_204） */
        "/mobile/status.php",         /* 旧版 Android/部分 ROM */
        "/hotspot-detect.html",       /* iOS / macOS */
        "/library/test/success.html", /* iOS / macOS 备用 */
        "/success.txt",               /* Firefox */
        "/connecttest.txt",           /* Windows NCSI */
        "/ncsi.txt",                  /* Windows 旧路径 */
        "/redirect",                  /* Windows 10/11 */
    };
    for (size_t i = 0; i < sizeof(probe_uris) / sizeof(probe_uris[0]); i++) {
        httpd_uri_t u = { .uri = probe_uris[i], .method = HTTP_GET,
                          .handler = netwifi_captive_probe_handler, .user_ctx = NULL };
        httpd_register_uri_handler(s_httpd, &u);
    }
    /* 浏览器随手输的任何域名/路径都回配网页（DNS 已把它们都解析到这里） */
    httpd_uri_t any = { .uri = "/*", .method = HTTP_GET,
                        .handler = netwifi_captive_probe_handler, .user_ctx = NULL };
    httpd_register_uri_handler(s_httpd, &any);

    /* ⑦ DNS 劫持 */
    err = netwifi_captive_start(ip_info.ip, s_portal_uri);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "DNS 劫持启动失败: %s", esp_err_to_name(err));
        httpd_stop(s_httpd);
        s_httpd = NULL;
        return err;
    }

    s_prov = true;
    if (s_scan_n < 0) {
        xTaskCreate(prov_scan_task, "prov_scan", 3072, NULL, 3, NULL);
    }

    /* ⑧ 配对码：每次开热点都换新码；定时器每秒检查一次超时/锁定 */
    s_pair_status = NETWIFI_PAIR_OK;
    pair_rotate("配网开启");
    if (!s_pair_timer) {
        const esp_timer_create_args_t ta = {
            .callback = pair_check_cb, .name = "nw_pair", .dispatch_method = ESP_TIMER_TASK,
        };
        esp_timer_create(&ta, &s_pair_timer);
    }
    if (s_pair_timer) esp_timer_start_periodic(s_pair_timer, 1000000);

    ESP_LOGI(TAG, "配网已启动：AP=%s，门户 %s，配对码 %s（探测请求 302 到本页）",
             netwifi_get_ap_ssid(), s_portal_uri, s_pair_code);
    return ESP_OK;
}

void netwifi_stop_provisioning(void)
{
    if (s_httpd) { httpd_stop(s_httpd); s_httpd = NULL; }
    netwifi_captive_stop();          /* 先关 DNS，避免客户端继续被解析到已下线的门户 */
    if (s_started) esp_wifi_set_mode(WIFI_MODE_STA);
    s_prov = false;
    if (s_pair_timer) esp_timer_stop(s_pair_timer);
    s_pair_code[0] = '\0';          /* 热点关了，码同时作废 */
    ESP_LOGI(TAG, "配网已停止，切回 STA");
}

/* ---------------- 配对码对外接口 ---------------- */

const char *netwifi_get_pair_code(void)
{
    /* 配网没开时返回空串：UI 据此判断「不显示配对码」 */
    return s_prov ? s_pair_code : "";
}

netwifi_pair_status_t netwifi_pair_status(void)
{
    return s_pair_status;
}

void netwifi_pair_ack(void)
{
    if (s_pair_status == NETWIFI_PAIR_WRONG || s_pair_status == NETWIFI_PAIR_ROTATED)
        s_pair_status = NETWIFI_PAIR_OK;
}

/* 校验配对码。返回 true = 通过；false = 不通过（调用方不得写入任何配置）。
 * 必须在 netwifi_apply_config() / wol_set_target() 之前调用。 */
static bool pair_verify(const char *code)
{
    if (!s_prov || s_pair_code[0] == '\0') return false;   /* 没开配网，谁都不能提交 */
    if (s_pair_lock) {
        s_pair_status = NETWIFI_PAIR_LOCKED;
        return false;
    }
    if (code && strlen(code) == 4 && strcmp(code, s_pair_code) == 0) {
        s_pair_wrong = 0;
        s_pair_status = NETWIFI_PAIR_OK;
        return true;
    }
    s_pair_wrong++;
    ESP_LOGW(TAG, "配对码错误（第 %d/%d 次）", s_pair_wrong, PAIR_MAX_WRONG);
    if (s_pair_wrong >= PAIR_MAX_WRONG) {
        s_pair_lock    = true;
        s_pair_lock_us = esp_timer_get_time();
        s_pair_status = NETWIFI_PAIR_LOCKED;
    } else {
        s_pair_status = NETWIFI_PAIR_WRONG;
    }
    return false;
}

bool netwifi_prov_active(void)
{
    return s_prov;
}
