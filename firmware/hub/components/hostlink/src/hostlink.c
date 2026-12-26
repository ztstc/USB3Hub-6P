/**
 * @file hostlink.c
 * @brief USB CDC 上位机链路：NDJSON 收发、命令分发、心跳判离线
 *
 * 协议见 docs/上位机协议规范.md（V1.0）。
 */

#include "hostlink.h"
#include "ui_core.h"
#include "ui_indev.h"
#include "driver/usb_serial_jtag.h"
#include "driver/uart.h"
#include "json_lite.h"
#include "weather_cfg.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "class/hid/hid_device.h"
#include "class/cdc/cdc_device.h"

#include "wol.h"
#include "netwifi.h"
#include "bsp_board.h"
#include "bsp_hub.h"
#include "bsp_hub.h"
#include "ui_state.h"
#include "ui_shell.h"
#include "ui_actions.h"
#include "dsh_status.h"
#include "ui_perf.h"
#include "ota.h"

#include "esp_log.h"
#include "esp_system.h"
#include "soc/rtc_cntl_reg.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "driver/usb_serial_jtag.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static const char *TAG = "hostlink";

/* Kconfig 兜底，便于组件单独复用 */
#ifndef CONFIG_HOSTLINK_RX_BUF
#define CONFIG_HOSTLINK_RX_BUF            4096
#endif
#ifndef CONFIG_HOSTLINK_TX_BUF
#define CONFIG_HOSTLINK_TX_BUF            4096
#endif
#ifndef CONFIG_HOSTLINK_OFFLINE_TIMEOUT_MS
#define CONFIG_HOSTLINK_OFFLINE_TIMEOUT_MS 6000
#endif
#ifndef CONFIG_HOSTLINK_STATE_PERIOD_MS
#define CONFIG_HOSTLINK_STATE_PERIOD_MS   2000
#endif
#ifndef CONFIG_ESP_CONSOLE_UART_BAUDRATE
#define CONFIG_ESP_CONSOLE_UART_BAUDRATE  921600
#endif

static hostlink_state_t   s_state;
static SemaphoreHandle_t  s_tx_lock;
static hostlink_ack_cb_t  s_ack_cb;
static hostlink_weather_cb_t s_weather_cb;
static bool               s_inited;
static uint32_t           s_cmd_seq;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* TinyUSB HID 原型：HID 64 字节报告承载 NDJSON 流。
 * 每份报告：[0..1] 小端长度 n (0..62)，[2..2+n) 为数据。
 * 这是原始字节流分包，不是每条 JSON 固定一包。 */
static bool s_use_tinyusb;
static esp_err_t s_usb_err;
extern volatile int g_tusb_diag;
static bool s_composite_mode;
static bool s_ota_boot_active;
static uint32_t s_ota_activity_ms;
#define OTA_MODE_MAGIC 0x4F54414Du
static RTC_NOINIT_ATTR uint32_t s_rtc_ota_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_ota_inv;
#define CDC_MODE_MAGIC 0x43444331u
static RTC_NOINIT_ATTR uint32_t s_rtc_cdc_magic;
static RTC_NOINIT_ATTR uint32_t s_rtc_cdc_inv;
static bool ota_boot_requested(void)
{
    return s_rtc_ota_magic == OTA_MODE_MAGIC && s_rtc_ota_inv == ~OTA_MODE_MAGIC;
}
static void set_ota_boot_request(bool on)
{
    s_rtc_ota_magic = on ? OTA_MODE_MAGIC : 0;
    s_rtc_ota_inv = on ? ~OTA_MODE_MAGIC : 0;
}
static bool cdc_boot_requested(void)
{
    return s_rtc_cdc_magic == CDC_MODE_MAGIC && s_rtc_cdc_inv == ~CDC_MODE_MAGIC;
}
static void set_cdc_boot_request(bool on)
{
    s_rtc_cdc_magic = on ? CDC_MODE_MAGIC : 0;
    s_rtc_cdc_inv = on ? ~CDC_MODE_MAGIC : 0;
}
static tusb_desc_device_t s_hid_dev = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200, .bDeviceClass = 0, .bDeviceSubClass = 0, .bDeviceProtocol = 0,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A, .idProduct = 0x4004, .bcdDevice = 0x0100,
    .iManufacturer = 0x01, .iProduct = 0x02, .iSerialNumber = 0x03, .bNumConfigurations = 0x01,
};
static uint8_t const s_hid_report_desc[] = { TUD_HID_REPORT_DESC_GENERIC_INOUT(64) };
enum { ITF_NUM_CDC = 0, ITF_NUM_HID = 2, ITF_NUM_TOTAL = 3 };
#define EPNUM_HID_IN 0x81
#define EPNUM_HID_OUT 0x01
#define EPNUM_CDC_NOTIF 0x82
#define EPNUM_CDC_OUT 0x03
#define EPNUM_CDC_IN 0x83
static uint8_t const s_fs_config_ota[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_NUM_TOTAL, 0,
                          TUD_CONFIG_DESC_LEN + TUD_HID_INOUT_DESC_LEN + TUD_CDC_DESC_LEN, 0x80, 100),
    TUD_CDC_DESCRIPTOR(ITF_NUM_CDC, 0, EPNUM_CDC_NOTIF, 8, EPNUM_CDC_OUT, EPNUM_CDC_IN, 64),
    TUD_HID_INOUT_DESCRIPTOR(ITF_NUM_HID, 0, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report_desc),
                             EPNUM_HID_OUT, EPNUM_HID_IN, CFG_TUD_HID_EP_BUFSIZE, 1),
};
static uint8_t const s_fs_config_hid[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_HID_INOUT_DESC_LEN, 0x80, 100),
    TUD_HID_INOUT_DESCRIPTOR(0, 0, HID_ITF_PROTOCOL_NONE, sizeof(s_hid_report_desc),
                             EPNUM_HID_OUT, EPNUM_HID_IN, CFG_TUD_HID_EP_BUFSIZE, 1),
};
static uint8_t s_hid_rx[16384];
static volatile uint16_t s_hid_head, s_hid_tail;
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_hid_report_desc;
}
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type, uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type, uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance; (void)report_id; (void)report_type;
    if (!buffer || bufsize < 2) return;
    uint16_t off = 0;
    /* Windows hidapi 写入时可能把 report ID 0 留在 OUT 缓存首字节，兼容两种布局。 */
    if (bufsize >= 3 && buffer[0] == 0 &&
        ((uint16_t)buffer[1] | ((uint16_t)buffer[2] << 8)) <= 62) off = 1;
    uint16_t n = (uint16_t)buffer[off] | ((uint16_t)buffer[off + 1] << 8);
    if (n > 62 || n + off + 2 > bufsize) return;
    for (uint16_t i = 0; i < n; i++) {
        uint16_t next = (uint16_t)((s_hid_head + 1) % sizeof(s_hid_rx));
        if (next == s_hid_tail) break;   /* 满：丢弃后续，等主机重试 */
        s_hid_rx[s_hid_head] = buffer[off + 2 + i];
        s_hid_head = next;
    }
}
static esp_err_t hostlink_usb_init(void)
{
    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG();
    cfg.task.xCoreID = 0;
    if (s_ota_boot_active) {
        /* OTA 模式：保持原 HID+CDC（PID 4005）配置不变。 */
        cfg.descriptor.full_speed_config = s_fs_config_ota;
    } else if (s_composite_mode) {
        /* 临时 CDC 会话：HID+CDC 复合，PID 仍为 4004；壁纸上完由上位机 ctl normal 退出。 */
        cfg.descriptor.device = &s_hid_dev;
        cfg.descriptor.full_speed_config = s_fs_config_ota;
    } else {
        /* 默认隐藏 CDC，只暴露 HID。 */
        cfg.descriptor.device = &s_hid_dev;
        cfg.descriptor.full_speed_config = s_fs_config_hid;
    }
    return tinyusb_driver_install(&cfg);
}
static bool hostlink_usb_connected(void)
{
    return s_use_tinyusb ? tud_mounted() : usb_serial_jtag_is_connected();
}

bool hostlink_usb_bus_active(void)
{
    /* PC 开机但上位机没运行时 USB 仍会持续 SOF；电脑关机/睡眠后主机停发 SOF，
     * TinyUSB 会置 suspended（即使主板 5V 常开、tud_mounted 仍为 true）。
     * 用它做独立于上位机的电脑开关机检测；普通 USB Serial/JTAG 退回到连接位。 */
    if (!s_use_tinyusb) return usb_serial_jtag_is_connected();
    return tud_mounted() && !tud_suspended();
}
static uint32_t hostlink_usb_read(uint8_t *buf, size_t cap, TickType_t wait)
{
    if (!s_use_tinyusb) return (uint32_t)usb_serial_jtag_read_bytes(buf, cap, wait);
    uint32_t n = 0;
    while (s_hid_tail != s_hid_head && n < cap) {
        buf[n++] = s_hid_rx[s_hid_tail];
        s_hid_tail = (uint16_t)((s_hid_tail + 1) % sizeof(s_hid_rx));
    }
    if (n == 0) vTaskDelay(wait);
    return n;
}
static esp_err_t hostlink_usb_write_wait(const uint8_t *buf, size_t len, int wait_limit)
{
    if (!s_use_tinyusb) {
        if (!usb_serial_jtag_is_connected()) return ESP_ERR_INVALID_STATE;
        int w = usb_serial_jtag_write_bytes(buf, len, pdMS_TO_TICKS(wait_limit >= 200 ? 200 : wait_limit));
        return w == (int)len ? ESP_OK : ESP_FAIL;
    }
    /* 电脑关机/拔出时 USB 会先断开或停止消费 HID OUT。
     * 普通状态/ack 用 wait_limit=2000ms 保持原有可靠性；
     * UI 按键/鲸鱼点击的 cmd 用 20ms 短等待 + 非阻塞 TX 锁，避免卡住 LVGL 任务。 */
    if (!tud_mounted()) return ESP_ERR_INVALID_STATE;
    size_t off = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > 62) n = 62;
        uint8_t report[64] = { 0 };
        report[0] = (uint8_t)n;
        report[1] = (uint8_t)(n >> 8);
        memcpy(report + 2, buf + off, n);
        bool ready = false;
        for (int wait = 0; wait < wait_limit; wait++) {
            if (!tud_mounted()) return ESP_ERR_INVALID_STATE;
            if (tud_hid_ready()) { ready = true; break; }
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        if (!ready) return ESP_ERR_TIMEOUT;
        if (!tud_hid_report(0, report, sizeof(report))) return ESP_FAIL;
        off += n;
    }
    return ESP_OK;
}

static esp_err_t hostlink_usb_write(const uint8_t *buf, size_t len)
{
    return hostlink_usb_write_wait(buf, len, 2000);
}

/** 最小限度的 JSON 字符串转义：只处理会破坏结构的 " 与 \ */
static void escape(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    if (!in) in = "";

    for (const char *p = in; *p && n + 2 < cap; p++) {
        if (*p == '"' || *p == '\\') out[n++] = '\\';
        out[n++] = *p;
    }
    out[n] = '\0';
}

static void format_page_order(char *out, size_t cap)
{
    size_t off = 0;
    for (int i = 0; i < UI_SHELL_PAGES && off + 4 < cap; i++) {
        off += snprintf(out + off, cap - off, "%s%u",
                        i ? "," : "", (unsigned)ui_state()->page_order[i]);
    }
}

static bool parse_page_order(const char *s, uint8_t out[UI_SHELL_PAGES])
{
    if (!s) return false;
    int seen = 0, idx = 0;
    const char *p = s;
    while (*p && idx < UI_SHELL_PAGES) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        if (*p < '0' || *p > '9') return false;
        int v = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            p++;
            if (v > 99) return false;
        }
        if (v < 0 || v >= UI_SHELL_PAGES || (seen & (1 << v))) return false;
        seen |= (1 << v);
        out[idx++] = (uint8_t)v;
    }
    if ((idx == 7 && seen == 0x7F) || (idx == 9 && seen == 0x1FF) ||
        (idx == 10 && seen == 0x3FF)) {
        /* 兼容旧上位机只发 7/9 个页面：新页面追加到末尾。 */
        for (int k = idx; k < UI_SHELL_PAGES; k++) out[k] = (uint8_t)k;
        return true;
    }
    return idx == UI_SHELL_PAGES && seen == ((1 << UI_SHELL_PAGES) - 1);
}

/* ------------------------------------------------------------------ 发送 */

static esp_err_t hostlink_send_ex(const char *json, TickType_t lock_wait, int write_wait)
{
    if (!s_inited || !json) {
        return ESP_ERR_INVALID_STATE;
    }

    size_t len = strlen(json);
    if (len == 0 || len >= HOSTLINK_LINE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    if (xSemaphoreTake(s_tx_lock, lock_wait) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    static char frame[HOSTLINK_LINE_MAX + 1];
    memcpy(frame, json, len);
    frame[len++] = '\n';
    esp_err_t err = hostlink_usb_write_wait((const uint8_t *)frame, len, write_wait);
    if (err != ESP_OK) ESP_LOGW(TAG, "TX 写入失败 %d", (int)err);

    xSemaphoreGive(s_tx_lock);
    return err;
}

esp_err_t hostlink_send(const char *json)
{
    return hostlink_send_ex(json, pdMS_TO_TICKS(1000), 2000);
}

esp_err_t hostlink_send_cmd(const char *op, int delay_s, char *id_out, size_t cap)
{
    if (!op || op[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    /* UI 按键/鲸鱼点击在电脑离线或关机过程中会调用这里；无上位机时直接返回，
     * 不锁 TX、不等待 USB，保证触摸和切页始终由 LVGL 及时处理。 */
    if (!hostlink_is_online() || !hostlink_usb_connected()) {
        return ESP_ERR_INVALID_STATE;
    }

    char id[16];
    snprintf(id, sizeof(id), "c-%u", (unsigned)(++s_cmd_seq));
    if (id_out && cap > 0) {
        snprintf(id_out, cap, "%s", id);
    }

    char json[160];
    snprintf(json, sizeof(json),
             "{\"t\":\"cmd\",\"id\":\"%s\",\"op\":\"%s\",\"delay_s\":%d}",
             id, op, delay_s);
    return hostlink_send_ex(json, pdMS_TO_TICKS(10), 20);
}

void hostlink_set_ack_cb(hostlink_ack_cb_t cb)
{
    s_ack_cb = cb;
}

void hostlink_set_weather_changed_cb(hostlink_weather_cb_t cb)
{
    s_weather_cb = cb;
}

/* ------------------------------------------------------------------ 帧处理 */

static void on_hello(const char *line)
{
    char host[HOSTLINK_HOST_MAX] = { 0 };
    char ip[16]   = { 0 };
    char bcast[16]= { 0 };
    char agent[16]= { 0 };
    char mac_s[20]= { 0 };

    json_get_str(line, "host",  host,  sizeof(host));
    json_get_str(line, "ip",    ip,    sizeof(ip));
    json_get_str(line, "bcast", bcast, sizeof(bcast));
    json_get_str(line, "agent", agent, sizeof(agent));

    bool mac_saved = false;
    if (json_get_str(line, "mac", mac_s, sizeof(mac_s))) {
        uint8_t m[WOL_MAC_LEN];
        /* hello 只是上位机自报身份，不能把本机 MAC 自动登记为 WOL 目标：
         * 用户没有登记电脑网卡时 WOL 页必须显示“未登记”，也不能被
         * 上位机每次重连覆盖掉已显式保存的 MAC。 */
        if (wol_parse_mac(mac_s, m) == ESP_OK) {
            memcpy(s_state.mac, m, WOL_MAC_LEN);
            s_state.has_mac = true;
        } else {
            ESP_LOGW(TAG, "hello 里的 MAC 格式非法（仅忽略，不写 WOL）: %s", mac_s);
        }
    }

    /* 只有 hello 带来了新值才覆盖，避免把已记住的主机名清空 */
    if (host[0])  snprintf(s_state.host,  sizeof(s_state.host),  "%s", host);
    if (ip[0])    snprintf(s_state.ip,    sizeof(s_state.ip),    "%s", ip);
    if (bcast[0]) snprintf(s_state.bcast, sizeof(s_state.bcast), "%s", bcast);
    if (agent[0]) snprintf(s_state.agent, sizeof(s_state.agent), "%s", agent);

    char ssid_esc[160];
    escape(netwifi_get_ssid(), ssid_esc, sizeof(ssid_esc));
    char wid_esc[WCFG_ID_MAX * 2];
    char wkey_esc[WCFG_KEY_MAX * 2];
    escape(wcfg_id_masked(),  wid_esc,  sizeof(wid_esc));
    escape(wcfg_key_masked(), wkey_esc, sizeof(wkey_esc));

    char host_esc[HOSTLINK_HOST_MAX * 2];
    escape(s_state.host, host_esc, sizeof(host_esc));
    char order_s[32];
    format_page_order(order_s, sizeof(order_s));

    /* cfg 里只放**脱敏**的天气凭据：屏上和线上一律不能出现 key 原文。
     * 上位机据此显示"已配置 (id=1000… key=15h…)"，而不是要求用户重输。 */
    char json[1200];
    snprintf(json, sizeof(json),
             "{\"t\":\"hello_ack\",\"v\":1,\"proto\":%d,\"min_agent\":\"2.0.0\","
             "\"dev\":\"USBHub\",\"fw\":\"%s\","
             "\"mac_saved\":%s,\"host\":\"%s\","
             "\"cfg\":{\"ssid\":\"%s\",\"has_pass\":%s,\"mac\":\"%s\","
             "\"wid\":\"%s\",\"wkey\":\"%s\",\"has_weather\":%s,"
             "\"page_mask\":%u,\"page_order\":\"%s\",\"default_page\":%d,\"remote_shutdown\":%s,"
             "\"idle_style\":%d,\"wall_theme\":%d,\"startup_page\":%d,\"startup_delay\":%d,"
             "\"shutdown_page\":%d,\"shutdown_delay\":%d,\"state_ms\":%d}}",
             HOSTLINK_PROTO_VERSION,
             esp_app_get_description()->version,
             mac_saved ? "true" : "false",
             host_esc,
             ssid_esc,
             netwifi_has_password() ? "true" : "false",
             wol_target_str(),
             wid_esc, wkey_esc,
             wcfg_configured() ? "true" : "false",
             (unsigned)ui_state()->page_mask,
             order_s,
             ui_state()->default_page,
             ui_state()->remote_shutdown ? "true" : "false",
             ui_state()->idle_style,
             ui_state()->wall_theme,
             ui_state()->startup_page,
             ui_state()->startup_delay,
             ui_state()->shutdown_page,
             ui_state()->shutdown_delay,
             ui_state()->telemetry_ms);

    hostlink_send(json);
    /* 串口也打一份：USB CDC 在 demo 板上枚举不出来时，仍能用 COM3 验证链路 */
    printf("DBG HELLOACK %s\n", json); fflush(stdout);
    ESP_LOGI(TAG, "hello from %s (%s) mac_saved=%d", s_state.host, s_state.ip, mac_saved);
}

static void on_metrics(const char *line)
{
    double d;

    int seq = 0;
    if (json_get_int(line, "seq", &seq)) {
        s_state.seq = (uint32_t)seq;
    }

    char model[48];
    if (json_get_str(line, "cpu.model", model, sizeof(model)) && model[0])
        snprintf(s_state.cpu_model, sizeof(s_state.cpu_model), "%s", model);
    if (json_get_num(line, "cpu.usage", &d)) s_state.cpu.usage = (float)d;
    if (json_get_num(line, "cpu.temp",  &d)) s_state.cpu.temp  = (int)d;
    if (json_get_num(line, "cpu.freq",  &d)) s_state.cpu.freq_mhz = (float)d;

    /* gpu 先清空：无独显时上位机发 []，不能沿用上一帧的 present */
    s_state.gpu.present = false;
    s_state.gpu_model[0] = '\0';
    if (json_get_num(line, "gpu.0.usage", &d)) {
        s_state.gpu.present = true;
        s_state.gpu.usage   = (float)d;
        if (json_get_str(line, "gpu.0.name", model, sizeof(model)) && model[0])
            snprintf(s_state.gpu_model, sizeof(s_state.gpu_model), "%s", model);
        if (json_get_num(line, "gpu.0.temp",      &d)) s_state.gpu.temp = (int)d;
        if (json_get_num(line, "gpu.0.mem_total", &d)) s_state.gpu.mem_total_mb = (int)d;
        if (json_get_num(line, "gpu.0.mem_used",  &d)) s_state.gpu.mem_used_mb  = (int)d;
    }

    if (json_get_num(line, "ram.total",   &d)) s_state.ram.total_gb = (float)d;
    if (json_get_num(line, "ram.used",    &d)) s_state.ram.used_gb  = (float)d;
    if (json_get_num(line, "ram.percent", &d)) s_state.ram.percent  = (float)d;

    if (json_get_num(line, "net.up",   &d)) s_state.net.up_mbps   = (float)d;
    if (json_get_num(line, "net.down", &d)) s_state.net.down_mbps = (float)d;

    bool b = false;
    s_state.ds_configured = false;
    s_state.ds_ok = false;
    s_state.ds_balance = 0.0f;
    s_state.ds_currency[0] = '\0';
    s_state.ds_error[0] = '\0';
    if (json_get_bool(line, "deepseek.configured", &b)) s_state.ds_configured = b;
    if (json_get_bool(line, "deepseek.ok", &b)) s_state.ds_ok = b;
    if (json_get_num(line, "deepseek.balance", &d)) s_state.ds_balance = (float)d;
    json_get_str(line, "deepseek.currency", s_state.ds_currency, sizeof(s_state.ds_currency));
    json_get_str(line, "deepseek.error", s_state.ds_error, sizeof(s_state.ds_error));

    s_state.last_rx_ms   = now_ms();
    s_state.has_metrics  = true;
    s_state.online       = true;
}

/** wcfg 的错误枚举 → 上位机可读的 err 代码（不要把中文文案塞进 JSON err） */
static const char *wcfg_err_code(wcfg_result_t r)
{
    switch (r) {
    case WCFG_ERR_ID_FORMAT:  return "weather_id";
    case WCFG_ERR_KEY_FORMAT: return "weather_key";
    case WCFG_ERR_ID_EMPTY:
    case WCFG_ERR_KEY_EMPTY:  return "weather_missing";
    default:                  return "weather_fail";
    }
}

static void hostlink_reload_idle_cb(void *arg)
{
    (void)arg;
    ui_shell_rebuild_page(UI_PG_IDLE);
}

static void on_cfg(const char *line)
{
    char id[24]    = { 0 };
    char ssid[80]  = { 0 };
    char pass[96]  = { 0 };
    char mac_s[24] = { 0 };
    char wid[WCFG_ID_MAX]   = { 0 };
    char wkey[WCFG_KEY_MAX] = { 0 };

    json_get_str(line, "id", id, sizeof(id));

    const char *err = "";
    bool ok = true;
    bool weather_changed = false;
    bool ui_state_dirty = false;

    bool has_ssid = json_get_str(line, "ssid", ssid, sizeof(ssid));
    bool has_mac  = json_get_str(line, "mac",  mac_s, sizeof(mac_s));
    bool has_pass = json_get_str(line, "pass", pass, sizeof(pass));
    bool has_wid  = json_get_str(line, "wid",  wid,  sizeof(wid));
    bool has_wkey = json_get_str(line, "wkey", wkey, sizeof(wkey));
    bool wclear   = false;
    json_get_bool(line, "wclear", &wclear);
    int page_mask = 0;
    bool has_page_mask = json_get_int(line, "page_mask", &page_mask);
    char order_s[32] = { 0 };
    bool has_order = json_get_str(line, "page_order", order_s, sizeof(order_s));
    uint8_t new_order[UI_SHELL_PAGES];
    bool order_valid = !has_order || parse_page_order(order_s, new_order);
    int default_page = 0;
    bool has_default_page = json_get_int(line, "default_page", &default_page);
    int idle_style = 0;
    bool has_idle_style = json_get_int(line, "idle_style", &idle_style);
    int wall_theme = 0;
    bool has_wall_theme = json_get_int(line, "wall_theme", &wall_theme);
    bool idle_style_changed = false;
    int start_page = -1;
    bool has_start_page = json_get_int(line, "startup_page", &start_page);
    int start_delay = 0;
    bool has_start_delay = json_get_int(line, "startup_delay", &start_delay);
    int shut_page = -1;
    bool has_shut_page = json_get_int(line, "shutdown_page", &shut_page);
    int shut_delay = 0;
    bool has_shut_delay = json_get_int(line, "shutdown_delay", &shut_delay);
    int state_ms = 2000;
    bool has_state_ms = json_get_int(line, "state_ms", &state_ms);
    bool rshut = false;
    bool has_rshut = json_get_bool(line, "remote_shutdown", &rshut);

    /* 一个字段都不带 = 查询当前配置（GUI 连上后先用它同步一次） */
    if (has_ssid) {
        if (ssid[0] == '\0') {
            ok = false;
            err = "ssid_empty";
        } else if (strlen(ssid) >= NETWIFI_SSID_MAX) {
            ok = false;
            err = "ssid_too_long";
        } else if (has_pass && pass[0] != '\0' && strlen(pass) < 8) {
            ok = false;
            err = "pass_too_short";
        } else if (has_pass && strlen(pass) >= NETWIFI_PASS_MAX) {
            ok = false;
            err = "pass_too_long";
        } else {
            /* 不带 pass → 传 NULL，netwifi 保留旧密码；带空串 → 开放网络 */
            esp_err_t e = netwifi_apply_config(ssid, has_pass ? pass : NULL);
            if (e != ESP_OK) {
                ok = false;
                err = (e == ESP_ERR_INVALID_SIZE) ? "pass_too_long" : "wifi_fail";
                ESP_LOGW(TAG, "cfg 应用 WiFi 失败: %s", esp_err_to_name(e));
            } else {
                ESP_LOGI(TAG, "cfg 已更新 WiFi: %s", ssid);
            }
        }
    }

    if (has_mac) {
        uint8_t m[WOL_MAC_LEN];
        if (wol_parse_mac(mac_s, m) != ESP_OK) {
            ok = false;
            if (err[0] == '\0') err = "mac_invalid";
        } else if (wol_set_target(m) != ESP_OK) {
            ok = false;
            if (err[0] == '\0') err = "nvs_fail";
        } else {
            memcpy(s_state.mac, m, WOL_MAC_LEN);
            s_state.has_mac = true;
            ESP_LOGI(TAG, "cfg 已更新开机 MAC: %s", wol_target_str());
        }
    }

    /* 天气凭据：id 与 key 必须成对下发（wcfg_set 会校验 8 位数字 / 20~32 位字母数字）。
     * wclear=true 用于"清除天气源"，与空串语义相同但更明确。 */
    if (wclear) {
        if (wcfg_clear() == ESP_OK) {
            weather_changed = true;
            ESP_LOGI(TAG, "cfg 已清除天气凭据");
        } else {
            ok = false;
            if (err[0] == '\0') err = "weather_fail";
        }
    } else if (has_wid || has_wkey) {
        if (!has_wid || !has_wkey) {
            ok = false;
            if (err[0] == '\0') err = "weather_missing";
        } else {
            wcfg_result_t r = wcfg_set(wid, wkey);
            if (r != WCFG_OK) {
                ok = false;
                if (err[0] == '\0') err = wcfg_err_code(r);
                ESP_LOGW(TAG, "cfg 天气凭据被拒绝: %s", wcfg_result_str(r));
            } else {
                weather_changed = true;
                ESP_LOGI(TAG, "cfg 已更新天气凭据：id=%s key=%s",
                         wcfg_id_masked(), wcfg_key_masked());
            }
        }
    }

    if (weather_changed) {
        /* 别等 30 分钟定时器：新凭据立即拉一次天气（main.c 注册的回调） */
        if (s_weather_cb) s_weather_cb();
    }

    if (has_page_mask) {
        uint32_t mask = (uint32_t)page_mask & UI_PAGE_MASK_ALL;
        mask |= UI_PAGE_BIT(UI_PG_SETTINGS);   /* 设置页固定显示 */
        if (mask == 0) mask = UI_PAGE_BIT(UI_PG_IDLE);
        ui_state()->page_mask = mask;
        ui_state_dirty = true;
        ESP_LOGI(TAG, "cfg 已更新页面位图: 0x%02X", (unsigned)mask);
    }
    if (has_rshut) {
        ui_state()->remote_shutdown = rshut;
        ui_state_dirty = true;
        ESP_LOGI(TAG, "cfg 远程关机: %s", rshut ? "允许" : "关闭");
    }
    if (has_order) {
        if (!order_valid) {
            ok = false;
            if (err[0] == '\0') err = "page_order_invalid";
        } else {
            memcpy(ui_state()->page_order, new_order, UI_SHELL_PAGES);
            ui_state()->page_order_rev++;
            ui_state_dirty = true;
            ESP_LOGI(TAG, "cfg 已更新页面顺序: %s", order_s);
        }
    }
    if (has_default_page) {
        if (default_page < 0 || default_page >= UI_SHELL_PAGES ||
            !(ui_state()->page_mask & (1u << default_page))) {
            ok = false;
            if (err[0] == '\0') err = "default_page_invalid";
        } else {
            ui_state()->default_page = default_page;
            ui_state_dirty = true;
        }
    }
    if (has_idle_style) {
        if (idle_style < 0 || idle_style > 2) {
            ok = false;
            if (err[0] == '\0') err = "idle_style_invalid";
        } else {
            idle_style_changed = (ui_state()->idle_style != idle_style);
            ui_state()->idle_style = idle_style;
            ui_state_dirty = true;
        }
    }
    if (has_wall_theme) {
        if (wall_theme < 0 || wall_theme > 1) {
            ok = false;
            if (err[0] == '\0') err = "wall_theme_invalid";
        } else {
            if (ui_state()->wall_theme != wall_theme) idle_style_changed = true;
            ui_state()->wall_theme = wall_theme;
            ui_state_dirty = true;
        }
    }
    if (has_start_page || has_start_delay) {
        int p = has_start_page ? start_page : ui_state()->startup_page;
        if (p < -1 || p >= UI_SHELL_PAGES) {
            ok = false;
            if (err[0] == '\0') err = "startup_page_invalid";
        } else {
            ui_state()->startup_page = p;
            if (has_start_delay) {
                if (start_delay < 0) start_delay = 0;
                if (start_delay > 300) start_delay = 300;
                ui_state()->startup_delay = start_delay;
            }
            ui_state_dirty = true;
            ESP_LOGI(TAG, "cfg 电脑开机自动页: page=%d delay=%d",
                     p, ui_state()->startup_delay);
        }
    }
    if (has_shut_page) {
        if (shut_page < -1 || shut_page >= UI_SHELL_PAGES) {
            ok = false;
            if (err[0] == '\0') err = "shutdown_page_invalid";
        } else {
            ui_state()->shutdown_page = shut_page;
            if (shut_delay < 0) shut_delay = 0;
            if (shut_delay > 300) shut_delay = 300;
            ui_state()->shutdown_delay = shut_delay;
            ui_state_dirty = true;
            ESP_LOGI(TAG, "cfg 电脑关机自动页: page=%d delay=%d", shut_page, shut_delay);
        }
    }
    if (has_state_ms) {
        if (state_ms < 200) state_ms = 200;   /* 电压电流采集上限5Hz */
        if (state_ms > 2000) state_ms = 2000;
        ui_state()->telemetry_ms = state_ms;
        ui_state_dirty = true;
        ESP_LOGI(TAG, "cfg 上位机实时状态周期: %d ms", state_ms);
    }

    char ssid_esc[160];
    escape(netwifi_get_ssid(), ssid_esc, sizeof(ssid_esc));
    char wid_esc[WCFG_ID_MAX * 2];
    char wkey_esc[WCFG_KEY_MAX * 2];
    escape(wcfg_id_masked(),  wid_esc,  sizeof(wid_esc));
    escape(wcfg_key_masked(), wkey_esc, sizeof(wkey_esc));

    char order_ack[32];
    format_page_order(order_ack, sizeof(order_ack));
    char json[1200];
    snprintf(json, sizeof(json),
             "{\"t\":\"cfg_ack\",\"id\":\"%s\",\"ok\":%s,\"err\":\"%s\","
             "\"ssid\":\"%s\",\"has_pass\":%s,\"mac\":\"%s\","
             "\"wid\":\"%s\",\"wkey\":\"%s\",\"has_weather\":%s,"
             "\"page_mask\":%u,\"page_order\":\"%s\",\"default_page\":%d,\"remote_shutdown\":%s,"
             "\"idle_style\":%d,\"wall_theme\":%d,\"startup_page\":%d,\"startup_delay\":%d,"
             "\"shutdown_page\":%d,\"shutdown_delay\":%d,\"state_ms\":%d}",
             id, ok ? "true" : "false", err,
             ssid_esc, netwifi_has_password() ? "true" : "false",
             wol_target_str(),
             wid_esc, wkey_esc,
             wcfg_configured() ? "true" : "false",
             (unsigned)ui_state()->page_mask,
             order_ack,
             ui_state()->default_page,
             ui_state()->remote_shutdown ? "true" : "false",
             ui_state()->idle_style,
             ui_state()->wall_theme,
             ui_state()->startup_page,
             ui_state()->startup_delay,
             ui_state()->shutdown_page,
             ui_state()->shutdown_delay,
             ui_state()->telemetry_ms);
    hostlink_send(json);
    printf("DBG CFGACK %s\n", json); fflush(stdout);
    if (ui_state_dirty) ui_state_save();
    if (idle_style_changed && ok) ui_post(hostlink_reload_idle_cb, NULL);
}

/* 上位机自动化/设置页通过 ctl 帧切换 HUB 主页面；跨任务必须投递到 UI 任务。 */
static void hostlink_goto_cb(void *arg)
{
    /* 自动化跳页不是触摸点击，绝不能经过 ui_do_act 里的"拖动后吞一次
     * 点击"保护；否则 HUB 屏上刚滑动过、或残留了 suppress 标志时，上位机
     * 发来的 goto 会被静默吞掉，所有自动跳页看起来都失效。 */
    if (ui_shell_in_sub()) ui_shell_back();
    ui_shell_go_page((ui_page_t)(intptr_t)arg);
}

static void on_ctl(const char *line)
{
    char id[24] = { 0 };
    char act[16] = { 0 };
    json_get_str(line, "id", id, sizeof(id));
    json_get_str(line, "act", act, sizeof(act));
    bool ok = false;
    bool enter_download = false;
    bool enter_ota_mode = false;
    bool enter_normal = false;
    bool enter_cdc_mode = false;
    if (strcmp(act, "goto") == 0) {
        int page = -1;
        if (json_get_int(line, "page", &page) && page >= 0 && page < UI_SHELL_PAGES) {
            ok = (ui_post(hostlink_goto_cb, (void *)(intptr_t)page) == ESP_OK);
        }
    } else if (strcmp(act, "download") == 0) {
        ok = true;
        enter_download = true;
    } else if (strcmp(act, "ota_mode") == 0) {
        ok = true;
        enter_ota_mode = true;
    } else if (strcmp(act, "normal") == 0) {
        ok = true;
        enter_normal = true;
    } else if (strcmp(act, "cdc_mode") == 0) {
        ok = true;
        enter_cdc_mode = true;
    }
    char ack[96];
    snprintf(ack, sizeof(ack), "{\"t\":\"ctl_ack\",\"id\":\"%s\",\"ok\":%s}",
             id, ok ? "true" : "false");
    hostlink_send(ack);
    if (enter_download) {
        bsp_hub_quiesce();
        vTaskDelay(pdMS_TO_TICKS(400));
        REG_WRITE(RTC_CNTL_OPTION1_REG,
                  REG_READ(RTC_CNTL_OPTION1_REG) | RTC_CNTL_FORCE_DOWNLOAD_BOOT);
        esp_restart();
    }
    if (enter_ota_mode) {
        set_ota_boot_request(true);
        bsp_hub_quiesce();
        vTaskDelay(pdMS_TO_TICKS(350));
        esp_restart();
    }
    if (enter_normal) {
        bsp_hub_quiesce();
        vTaskDelay(pdMS_TO_TICKS(350));
        esp_restart();
    }
    if (enter_cdc_mode) {
        set_cdc_boot_request(true);
        bsp_hub_quiesce();
        vTaskDelay(pdMS_TO_TICKS(350));
        esp_restart();
    }
}

static void on_ack(const char *line)
{
    char id[24]  = { 0 };
    char err[32] = { 0 };
    bool ok = false;

    json_get_str(line, "id", id, sizeof(id));
    json_get_str(line, "err", err, sizeof(err));
    json_get_bool(line, "ok", &ok);

    ESP_LOGI(TAG, "cmd ack: id=%s ok=%d err=%s", id, ok, err);
    if (s_ack_cb) {
        s_ack_cb(id, ok, err);
    }
}

/* ------------------------------------------------------------------ 调试通道
 *
 * 目的：让开发方**自己验证交互**，不必反复麻烦别人手点屏幕。
 *   {"t":"dbg","cmd":"touch","x":120,"y":80,"p":1}   注入按下
 *   {"t":"dbg","cmd":"touch","p":0}                   注入松开（沿用上次坐标）
 *   {"t":"dbg","cmd":"touch","off":1}                 关闭注入，恢复真实触摸
 *   {"t":"dbg","cmd":"shot","s":2}                    导出当前画面（s=采样步长）
 *
 * 截图直接从 LVGL 的 DIRECT 绘图缓冲读 —— 那块内存任意时刻都保存着
 * 完整一屏，不需要 lv_snapshot（本工程未启用），也不占用额外内存。
 * 输出格式故意不用 JSON（190KB 转 JSON 太浪费），用带标记的纯文本：
 *     SHOTB <w> <h>
 *     每行一个像素行，每个像素 4 个 hex 字符（RGB565 原生小端顺序）
 *     SHOTE
 * 上位机按标记切出来即可还原成图。
 */
static bool dbg_err(int err)
{
    if (err == ESP_OK) return false;
    printf("DBG err=%s\n", esp_err_to_name((esp_err_t)err));
    fflush(stdout);
    return true;
}

static void on_dbg(const char *line)
{
    char cmd[16] = { 0 };
    if (!json_get_str(line, "cmd", cmd, sizeof(cmd))) {
        hostlink_send("{\"t\":\"dbg\",\"ok\":0,\"err\":\"no_cmd\"}");
        return;
    }
    if (strcmp(cmd, "usbprobe") == 0) {
        char b[128];
        snprintf(b, sizeof(b), "{\"t\":\"usbprobe\",\"err\":%d,\"name\":\"%s\",\"diag\":%d}",
                 (int)s_usb_err, esp_err_to_name(s_usb_err), (int)g_tusb_diag);
        hostlink_send(b);
        return;
    }
    if (strcmp(cmd, "hub") == 0) {
        hub_status_t h;
        esp_err_t e = bsp_hub_poll(&h);
        int connected = 0;
        for (int i = 0; i < HUB_PORT_NUM; i++) if (h.port[i].connected) connected++;
        char b[192];
        snprintf(b, sizeof(b),
                 "{\"t\":\"hub_dbg\",\"err\":%d,\"name\":\"%s\",\"up3\":%d,\"up2\":%d,\"speed\":%d,\"connected\":%d}",
                 (int)e, esp_err_to_name(e), (int)h.upstream_u3, (int)h.upstream_u2,
                 (int)h.upstream_speed, connected);
        hostlink_send(b);
        return;
    }
    if (strcmp(cmd, "page") == 0) {
        char b[128];
        snprintf(b, sizeof(b),
                 "{\"t\":\"page_dbg\",\"page\":%d,\"sub\":%d,\"ovc\":%d}",
                 (int)ui_shell_cur_page(), ui_shell_in_sub() ? 1 : 0,
                 (int)bsp_board_state()->ovc_mask);
        hostlink_send(b);
        return;
    }
    /* OTA 调试回读：无需等 UI 刷新即可查看检查状态与具体失败原因。 */
    if (strcmp(cmd, "ota") == 0) {
        const ota_info_t *o = ota_get_info();
        char b[224];
        snprintf(b, sizeof(b),
                 "{\"t\":\"ota_dbg\",\"state\":%d,\"cur\":\"%s\",\"new\":\"%s\",\"err\":\"%s\",\"progress\":%d}",
                 (int)o->state, o->cur_ver, o->new_ver, o->err, o->progress);
        hostlink_send(b);
        return;
    }
    /* DSH 工作状态回读：HID / UART 都能用，用于无屏调试与回归测试。 */
    if (strcmp(cmd, "dsh") == 0) {
        dsh_status_snapshot_t st;
        dsh_status_get(&st);
        uint32_t age_ms = st.online ? (uint32_t)(now_ms() - st.updated_ms) : 0u;
        char b[192];
        snprintf(b, sizeof(b),
                 "{\"t\":\"dsh_dbg\",\"online\":%d,\"working\":%d,\"active\":%u,"
                 "\"live\":%u,\"seq\":%u,\"age_ms\":%u}",
                 st.online ? 1 : 0, st.working ? 1 : 0,
                 (unsigned)st.active, (unsigned)st.live,
                 (unsigned)st.seq, (unsigned)age_ms);
        hostlink_send(b);
        return;
    }
    if (strcmp(cmd, "pcstate") == 0) {
        const bsp_state_t *st = bsp_board_state();
        bool hub_up = st && (st->hub.upstream_u2 || st->hub.upstream_u3 ||
                             st->hub.upstream_speed != HUB_SPD_NONE);
        char b[160];
        snprintf(b, sizeof(b),
                 "{\"t\":\"pcstate\",\"usb\":%d,\"bus_active\":%d,\"hub_up\":%d,\"online\":%d}",
                 hostlink_usb_connected() ? 1 : 0,
                 hostlink_usb_bus_active() ? 1 : 0,
                 hub_up ? 1 : 0,
                 (hostlink_usb_bus_active() || hub_up) ? 1 : 0);
        hostlink_send(b);
        return;
    }
    if (strcmp(cmd, "perf") == 0) {
        bool reset = false;
        json_get_bool(line, "reset", &reset);
        static char perf_buf[1024];
        ui_perf_json(perf_buf, sizeof(perf_buf));
        hostlink_send(perf_buf);
        if (reset) ui_perf_reset();
        return;
    }
    if (strcmp(cmd, "bc_read") == 0) {
        uint8_t b[33] = { 0 };
        int n = bsp_hub_read_cfg(0xD3, b, 32);
        char out[256];
        snprintf(out, sizeof(out),
                 "{\"t\":\"bc_dbg\",\"n\":%d,\"d3\":%u,\"bit4\":%d,\"hex\":\"%02X %02X %02X %02X\"}",
                 n, (unsigned)b[0], (b[0] & 0x10) ? 1 : 0,
                 b[0], b[1], b[2], b[3]);
        hostlink_send(out);
        return;
    }
    if (strcmp(cmd, "bc_on") == 0) {
        uint8_t b[33] = { 0 };
        int n = bsp_hub_read_cfg(0xD3, b, 32);
        if (n <= 0) {
            hostlink_send("{\"t\":\"bc_on\",\"ok\":0,\"err\":\"read_d3_failed\"}");
            return;
        }
        uint8_t old = b[0];
        b[0] = (uint8_t)(old | 0x10);
        int w = bsp_hub_write_cfg(0xD3, b, 1);
        vTaskDelay(pdMS_TO_TICKS(50));
        uint8_t v[33] = { 0 };
        int n2 = bsp_hub_read_cfg(0xD3, v, 32);
        char out[192];
        snprintf(out, sizeof(out),
                 "{\"t\":\"bc_on\",\"ok\":%d,\"w\":%d,\"old\":%u,\"now\":%u,\"bit4\":%d,\"n\":%d}",
                 (w == 0 && n2 > 0 && (v[0] & 0x10)) ? 1 : 0, w, (unsigned)old,
                 (unsigned)v[0], (v[0] & 0x10) ? 1 : 0, n2);
        hostlink_send(out);
        ESP_LOGI(TAG, "BC_EN test: oldD3=0x%02X write=%d newD3=0x%02X", old, w, v[0]);
        return;
    }

    /* ---- 直接注入触点（旧接口，保留兼容）---- */
    if (strcmp(cmd, "touch") == 0) {
        int off = 0;
        json_get_int(line, "off", &off);
        if (off) {
            ui_indev_sim_set(-1, -1, 0, -1);
            printf("DBG sim=off\n"); fflush(stdout);
            return;
        }
        int x = -1, y = -1, p = 0;
        json_get_int(line, "x", &x);
        json_get_int(line, "y", &y);
        json_get_int(line, "p", &p);
        ui_indev_sim_set(x, y, p, 1);
        printf("DBG touch=%d,%d,%d\n", x, y, p); fflush(stdout);
        return;
    }

    /* ---- 调试：强制息屏/点亮 ---- */
    if (strcmp(cmd, "screen") == 0) {
        int p = 0;
        json_get_int(line, "p", &p);
        ui_debug_screen_force(p ? 1 : 0);
        printf("DBG screen_force=%d\n", p ? 1 : 0); fflush(stdout);
        return;
    }

    /* ---- 一次完整点按：按下 60ms 后自动松开，由 UI 任务按帧推进 ---- */
    if (strcmp(cmd, "tap") == 0) {
        int x = -1, y = -1, ms = 60;
        json_get_int(line, "x", &x);
        json_get_int(line, "y", &y);
        json_get_int(line, "ms", &ms);
        if (x < 0 || y < 0) { printf("DBG err=bad_xy\n"); return; }
        dbg_err(ui_debug_tap(x, y, ms));
        return;
    }

    /* ---- 长按：给复位电量/恢复出厂这类 hold 按钮的自动化用 ---- */
    if (strcmp(cmd, "hold") == 0) {
        int x = -1, y = -1, ms = 1500;
        json_get_int(line, "x", &x);
        json_get_int(line, "y", &y);
        json_get_int(line, "ms", &ms);
        if (x < 0 || y < 0) { printf("DBG err=bad_xy\n"); return; }
        dbg_err(ui_debug_hold(x, y, ms));
        return;
    }

    /* ---- 按文字找按钮并点中心：布局改了也不用改脚本坐标 ---- */
    if (strcmp(cmd, "tap_text") == 0) {
        char text[48] = { 0 };
        if (!json_get_str(line, "s", text, sizeof(text)))
            json_get_str(line, "text", text, sizeof(text));
        if (!text[0]) { printf("DBG err=no_text\n"); return; }
        dbg_err(ui_debug_tap_text(text));
        return;
    }

    /* ---- 滑动：用于翻页/列表滚动回归 ---- */
    if (strcmp(cmd, "swipe") == 0) {
        int x1 = -1, y1 = -1, x2 = -1, y2 = -1, ms = 250;
        json_get_int(line, "x1", &x1);
        json_get_int(line, "y1", &y1);
        json_get_int(line, "x2", &x2);
        json_get_int(line, "y2", &y2);
        json_get_int(line, "ms", &ms);
        if (x1 < 0 || y1 < 0 || x2 < 0 || y2 < 0) {
            printf("DBG err=bad_xy\n"); return;
        }
        dbg_err(ui_debug_swipe(x1, y1, x2, y2, ms));
        return;
    }

    /* ---- 截图：投递到 UI 任务，保证是渲染完的整屏 ---- */
    if (strcmp(cmd, "shot") == 0) {
        int step = 2;
        json_get_int(line, "s", &step);
        if (step < 1) step = 1;
        dbg_err(ui_debug_shot_async(step));
        return;
    }

    /* 0.9.7+ 默认 HID-only、没有 UART 口时，用 HID 分片导出整屏。 */
    if (strcmp(cmd, "shot_hid") == 0) {
        int step = 2;
        json_get_int(line, "s", &step);
        if (step < 1) step = 1;
        dbg_err(ui_debug_shot_hid_async(step));
        return;
    }

    /* ---- 当前屏可点控件清单（回归基线 / 自查热区大小）---- */
    if (strcmp(cmd, "hits") == 0) {
        dbg_err(ui_debug_dump_hits());
        return;
    }

    /* ---- 当前页面状态 ---- */
    if (strcmp(cmd, "state") == 0) {
        dbg_err(ui_debug_dump_state());
        return;
    }

    /* ---- 逐页 render 探针（临时切页，结束后恢复）---- */
    if (strcmp(cmd, "render") == 0) {
        dbg_err(ui_debug_render_probe());
        return;
    }

    hostlink_send("{\"t\":\"dbg\",\"ok\":0,\"err\":\"unknown_cmd\"}");
    printf("DBG err=unknown_cmd\n");
}

/* ------------------------------------------------------------------ 自定义待机壁纸上传
 * 存在 storage 原始分区：16 字节头（UBW1 + 宽高 + 大小）+ 560*170 RGB565。
 * 上位机按 1024 字节分块（base64），每块等设备 wall_ack 后再发下一块。
 * 不使用文件系统，避免占用 NVS / 破坏 SPIFFS 逻辑。 */
#define WALL_W 560
#define WALL_H 170
#define WALL_BYTES (WALL_W * WALL_H * 2)
#define WALL_HDR 16
#define WALL_ERASE_SIZE 192512u

static uint32_t s_wall_off;
static bool s_wall_active;

static const esp_partition_t *wall_partition(void)
{
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                    ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "storage");
}

static void wall_ack(int off, bool ok)
{
    char j[96];
    snprintf(j, sizeof(j), "{\"t\":\"wall_ack\",\"off\":%d,\"ok\":%s}",
             off, ok ? "true" : "false");
    hostlink_send(j);
}

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int b64decode(const char *s, uint8_t *out, int cap)
{
    uint32_t val = 0;
    int bits = -8, o = 0;
    for (; *s; s++) {
        if (*s == '=') break;
        int v = b64val(*s);
        if (v < 0) continue;
        val = (val << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 0) {
            if (o >= cap) return -1;
            out[o++] = (uint8_t)((val >> bits) & 0xFFu);
            bits -= 8;
        }
    }
    return o;
}

static void on_wall_begin(const char *line)
{
    int total = 0;
    json_get_int(line, "total", &total);
    const esp_partition_t *part = wall_partition();
    if (!part || total != WALL_BYTES) {
        wall_ack(-1, false);
        return;
    }
    esp_err_t e = esp_partition_erase_range(part, 0, WALL_ERASE_SIZE);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "壁纸分区擦除失败: %s", esp_err_to_name(e));
        wall_ack(-1, false);
        return;
    }
    s_wall_off = 0;
    s_wall_active = true;
    wall_ack(-1, true);
}

static void on_wall_chunk(const char *line)
{
    int off = -1;
    json_get_int(line, "off", &off);
    /* 约 2.8KB 的局部缓冲会超过 hostlink 任务栈，必须放静态区。 */
    static char b64[1700];
    static uint8_t raw[1100];
    if (!s_wall_active || off < 0 ||
        !json_get_str(line, "data", b64, sizeof(b64))) {
        wall_ack(off, false);
        return;
    }
    int n = b64decode(b64, raw, sizeof(raw));
    const esp_partition_t *part = wall_partition();
    if (!part || n <= 0) {
        wall_ack(off, false);
        return;
    }
    /* 上位机没收到 ack 时会重发同一块；若这块已经写入，幂等返回成功，
     * 否则会误报 off mismatch 导致整次上传失败。 */
    if ((uint32_t)off < s_wall_off) {
        bool already = (uint32_t)off + (uint32_t)n <= s_wall_off;
        wall_ack(off, already);
        return;
    }
    if ((uint32_t)off != s_wall_off || s_wall_off + (uint32_t)n > WALL_BYTES) {
        wall_ack(off, false);
        return;
    }
    esp_err_t e = esp_partition_write(part, WALL_HDR + s_wall_off, raw, n);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "壁纸写入失败 off=%d: %s", off, esp_err_to_name(e));
        s_wall_active = false;
        wall_ack(off, false);
        return;
    }
    s_wall_off += (uint32_t)n;
    wall_ack(off, true);
}

static void on_wall_end(const char *line)
{
    (void)line;
    const esp_partition_t *part = wall_partition();
    bool ok = s_wall_active && part && s_wall_off == WALL_BYTES;
    if (ok) {
        uint8_t h[WALL_HDR] = { 0 };
        h[0] = 'U'; h[1] = 'B'; h[2] = 'W'; h[3] = '1';
        h[4] = WALL_W & 0xFF; h[5] = (WALL_W >> 8) & 0xFF;
        h[6] = WALL_H & 0xFF; h[7] = (WALL_H >> 8) & 0xFF;
        uint32_t sz = WALL_BYTES;
        for (int i = 0; i < 4; i++) h[8 + i] = (sz >> (8 * i)) & 0xFF;
        ok = esp_partition_write(part, 0, h, WALL_HDR) == ESP_OK;
    }
    s_wall_active = false;
    if (ok) {
        ui_state()->idle_style = 2;
        ui_state_save();
        ui_post(hostlink_reload_idle_cb, NULL);
        ESP_LOGI(TAG, "自定义壁纸上架完成，待机风格切换为壁纸模式");
    }
    wall_ack(WALL_BYTES, ok);
}

static void on_music(const char *line)
{
    char spec[160] = { 0 };
    json_get_str(line, "title", s_state.music_title, sizeof(s_state.music_title));
    json_get_str(line, "artist", s_state.music_artist, sizeof(s_state.music_artist));
    json_get_str(line, "lyric", s_state.music_lyric, sizeof(s_state.music_lyric));
    json_get_str(line, "next", s_state.music_next, sizeof(s_state.music_next));
    int prog = s_state.music_progress;
    if (json_get_int(line, "progress", &prog)) {
        if (prog < 0) prog = 0;
        if (prog > 100) prog = 100;
        s_state.music_progress = prog;
    }
    bool playing = s_state.music_playing;
    if (json_get_bool(line, "playing", &playing)) s_state.music_playing = playing;
    if (json_get_str(line, "spec", spec, sizeof(spec))) {
        const char *p = spec;
        for (int i = 0; i < 24; i++) {
            while (*p == ' ' || *p == ',') p++;
            if (!*p) break;
            int v = 0;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); if (v > 999) break; }
            if (v < 0) v = 0;
            if (v > 100) v = 100;
            s_state.music_spec[i] = (uint8_t)v;
            while (*p && *p != ',') p++;
        }
    }
    s_state.music_has = true;
    s_state.music_seq++;
    s_state.music_rx_ms = now_ms();
}

/* ---------------- HID 上传固件到未运行的 OTA 分区 ----------------
 * 与壁纸一样用 base64 分块 + 每块 ACK；写入的是 esp_ota_get_next_update_partition，
 * 不会擦写当前正在运行的固件。写入完成由 esp_ota_end 校验，再 set_boot_partition，
 * 新固件首次启动处于 PENDING_VERIFY，主程序自检失败或复位时由 bootloader 自动回滚。 */
static esp_ota_handle_t s_ota_handle;
static const esp_partition_t *s_ota_part;
static uint32_t s_ota_off;
static uint32_t s_ota_total;
static bool s_ota_active;
static char s_ota_ackbuf[128];

static void hostlink_cdc_send(const char *json)
{
    if (!tud_cdc_n_connected(0)) return;
    size_t len = strlen(json);
    tud_cdc_n_write(0, json, (uint32_t)len);
    tud_cdc_n_write(0, "\n", 1);
    tud_cdc_n_write_flush(0);
}

static void ota_ack(const char *kind, int off, bool ok)
{
    s_ota_activity_ms = now_ms();
    snprintf(s_ota_ackbuf, sizeof(s_ota_ackbuf),
             "{\"t\":\"ota_ack\",\"kind\":\"%s\",\"off\":%d,\"ok\":%s}",
             kind, off, ok ? "true" : "false");
    /* OTA 升级的批量数据走 CDC Bulk；ACK 也从 CDC 回到上位机。 */
    hostlink_cdc_send(s_ota_ackbuf);
}

static void on_ota_begin(const char *line)
{
    int total = 0;
    json_get_int(line, "total", &total);
    if (s_ota_active) {
        esp_ota_abort(s_ota_handle);
        s_ota_active = false;
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || total <= 0 || (uint32_t)total > part->size) {
        s_state.ota_status = 5;
        ota_ack("begin", -1, false);
        return;
    }
    esp_err_t e = esp_ota_begin(part, (size_t)total, &s_ota_handle);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "OTA begin 失败: %s", esp_err_to_name(e));
        s_state.ota_status = 5;
        ota_ack("begin", -1, false);
        return;
    }
    s_ota_part = part;
    s_ota_off = 0;
    s_ota_total = (uint32_t)total;
    s_ota_active = true;
    s_state.ota_status = 2;
    s_state.ota_progress = 0;
    s_ota_activity_ms = now_ms();
    ESP_LOGI(TAG, "OTA 上传开始: total=%d, 目标分区=%s", total, part->label);
    ota_ack("begin", -1, true);
}

static void on_ota_chunk(const char *line)
{
    int off = -1;
    json_get_int(line, "off", &off);
    static char b64[1700];
    static uint8_t raw[1100];
    if (!s_ota_active || off < 0 || !json_get_str(line, "data", b64, sizeof(b64))) {
        ota_ack("chunk", off, false);
        return;
    }
    int n = b64decode(b64, raw, sizeof(raw));
    if (n <= 0) {
        s_state.ota_status = 5;
        ota_ack("chunk", off, false);
        return;
    }
    /* 重试同一块：已经写入过就幂等成功。 */
    if ((uint32_t)off < s_ota_off) {
        bool already = (uint32_t)off + (uint32_t)n <= s_ota_off;
        ota_ack("chunk", off, already);
        return;
    }
    if ((uint32_t)off != s_ota_off || s_ota_off + (uint32_t)n > s_ota_total) {
        ota_ack("chunk", off, false);
        return;
    }
    esp_err_t e = esp_ota_write(s_ota_handle, raw, (size_t)n);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "OTA write 失败 off=%d: %s", off, esp_err_to_name(e));
        esp_ota_abort(s_ota_handle);
        s_ota_active = false;
        s_state.ota_status = 5;
        ota_ack("chunk", off, false);
        return;
    }
    s_ota_off += (uint32_t)n;
    s_state.ota_progress = (int)((s_ota_off * 100u) / s_ota_total);
    s_ota_activity_ms = now_ms();
    ota_ack("chunk", off, true);
}

static void on_ota_end(const char *line)
{
    (void)line;
    bool ok = s_ota_active && s_ota_off == s_ota_total;
    if (ok) {
        s_state.ota_status = 3;
        s_state.ota_progress = 100;
        esp_err_t e = esp_ota_end(s_ota_handle);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "OTA 镜像校验失败: %s", esp_err_to_name(e));
            ok = false;
        } else {
            e = esp_ota_set_boot_partition(s_ota_part);
            if (e != ESP_OK) {
                ESP_LOGE(TAG, "OTA 切换启动分区失败: %s", esp_err_to_name(e));
                ok = false;
            }
        }
    }
    if (!ok) {
        if (s_ota_active) esp_ota_abort(s_ota_handle);
        s_ota_active = false;
        s_state.ota_status = 5;
        ota_ack("end", -1, false);
        return;
    }
    s_ota_active = false;
    s_state.ota_status = 4;
    ESP_LOGI(TAG, "OTA 镜像校验通过，已设置下次从 %s 启动，即将重启", s_ota_part->label);
    ota_ack("end", -1, true);
    bsp_hub_quiesce();
    vTaskDelay(pdMS_TO_TICKS(1600));
    esp_restart();
}

static void handle_line(const char *line)
{
    if (line[0] != '{') {
        /* ROM 日志、复位残留、误敲键盘都会到这里，静默丢弃 */
        s_state.drop_frames++;
        return;
    }

    char t[24] = { 0 };
    if (!json_get_str(line, "t", t, sizeof(t))) {
        s_state.drop_frames++;
        hostlink_send("{\"t\":\"err\",\"code\":\"no_type\"}");
        return;
    }

    s_state.rx_frames++;

    if (strcmp(t, "hello") == 0) {
        on_hello(line);
    } else if (strcmp(t, "metrics") == 0) {
        on_metrics(line);
    } else if (strcmp(t, "music") == 0) {
        on_music(line);
    } else if (strcmp(t, "cfg") == 0) {
        on_cfg(line);
    } else if (strcmp(t, "wall_begin") == 0) {
        on_wall_begin(line);
    } else if (strcmp(t, "wall") == 0) {
        on_wall_chunk(line);
    } else if (strcmp(t, "wall_end") == 0) {
        on_wall_end(line);
    } else if (strcmp(t, "ota_begin") == 0) {
        on_ota_begin(line);
    } else if (strcmp(t, "ota_chunk") == 0) {
        on_ota_chunk(line);
    } else if (strcmp(t, "ota_end") == 0) {
        on_ota_end(line);
    } else if (strcmp(t, "ota_manifest") == 0) {
        ota_accept_host_manifest(line);
    } else if (strcmp(t, "ack") == 0) {
        on_ack(line);
    } else if (strcmp(t, "ctl") == 0) {
        on_ctl(line);
    } else if (strcmp(t, "ping") == 0) {
        char id[24] = { 0 };
        json_get_str(line, "id", id, sizeof(id));
        char json[64];
        snprintf(json, sizeof(json), "{\"t\":\"pong\",\"id\":\"%s\"}", id);
        hostlink_send(json);
    } else if (strcmp(t, "dbg") == 0) {
        on_dbg(line);
    } else if (strcmp(t, "bye") == 0) {
        s_state.online = false;
        ESP_LOGI(TAG, "上位机主动下线");
    } else {
        char json[128];
        snprintf(json, sizeof(json),
                 "{\"t\":\"err\",\"code\":\"unknown_type\",\"t_orig\":\"%s\"}", t);
        hostlink_send(json);
    }
}

/* ------------------------------------------------------------------ 设备状态上报 */

static void send_state(void)
{
    const bsp_state_t *b = bsp_board_state();

    char pw[128], vv[96], ii[128], rx[128], tx[128], spd[32];
    int off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(pw + off, sizeof(pw) - off, "%s%.2f",
                        i ? "," : "", (double)(b->mon[i].power_mw / 1000.0f));
        if (off >= (int)sizeof(pw)) break;
    }
    off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(vv + off, sizeof(vv) - off, "%s%.2f",
                        i ? "," : "", (double)(b->mon[i].vbus_mv / 1000.0f));
        if (off >= (int)sizeof(vv)) break;
    }
    off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(ii + off, sizeof(ii) - off, "%s%.3f",
                        i ? "," : "", (double)(b->mon[i].current_ma / 1000.0f));
        if (off >= (int)sizeof(ii)) break;
    }
    off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(rx + off, sizeof(rx) - off, "%s%u",
                        i ? "," : "", (unsigned)b->hub.port[i].rx_bps);
        if (off >= (int)sizeof(rx)) break;
    }
    off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(tx + off, sizeof(tx) - off, "%s%u",
                        i ? "," : "", (unsigned)b->hub.port[i].tx_bps);
        if (off >= (int)sizeof(tx)) break;
    }

    off = 0;
    for (int i = 0; i < 6; i++) {
        off += snprintf(spd + off, sizeof(spd) - off, "%s%u",
                        i ? "," : "", (unsigned)b->hub.port[i].speed);
        if (off >= (int)sizeof(spd)) break;
    }

    char wifi_esc[64];
    escape(netwifi_state_str(), wifi_esc, sizeof(wifi_esc));

    /* V1.7：字段由 fault 改名为 anom，语义从「CH217A FLAG# 硬件故障位」
     * 变为「基于 INA3221 的疑似限流只读推断位」。上位机不得再把它当作
     * 已断电/已过流处理，固件也不再有任何端口电源动作。 */
    char json[1024];
    snprintf(json, sizeof(json),
             "{\"t\":\"state\",\"up\":%s,\"w\":%.1f,\"pw\":[%s],"
             "\"v\":[%s],\"i\":[%s],\"rx\":[%s],\"tx\":[%s],\"spd\":[%s],\"anom\":%u,"
             "\"page\":%u,\"wifi\":\"%s\",\"uptime\":%u}",
             b->hub.upstream_u3 ? "true" : "false",
             (double)b->total_w, pw, vv, ii, rx, tx, spd,
             (unsigned)b->anomaly_mask, (unsigned)ui_shell_cur_page(),
             wifi_esc, (unsigned)b->uptime_s);
    hostlink_send(json);
}

/* ------------------------------------------------------------------ 接收任务 */

static void rx_task(void *arg)
{
    (void)arg;

    static char line[HOSTLINK_LINE_MAX];
    size_t len = 0;

    uint8_t buf[256];
    uint32_t last_usb_check = 0;
    uint32_t last_state_tx  = 0;

    while (1) {
        int n = (int)hostlink_usb_read(buf, sizeof(buf), pdMS_TO_TICKS(200));

        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];

            if (c == '\n') {
                if (len > 0) {
                    if (line[len - 1] == '\r') len--;
                    line[len] = '\0';
                    handle_line(line);
                }
                len = 0;
                continue;
            }

            if (len < sizeof(line) - 1) {
                line[len++] = c;
            } else {
                /* 超长且一直没有换行：清空并报错，避免把后面的正常帧也吞掉 */
                len = 0;
                s_state.drop_frames++;
                hostlink_send("{\"t\":\"err\",\"code\":\"frame_too_long\"}");
            }
        }

        uint32_t now = now_ms();

        /* usb_serial_jtag_is_connected() 在每个 tick 有额外开销，1Hz 足够 */
        if (now - last_usb_check >= 1000) {
            last_usb_check = now;
            bool was = s_state.online;
            s_state.usb = hostlink_usb_connected();
            s_state.online = hostlink_is_online();

            if (was != s_state.online) {
                ESP_LOGI(TAG, "上位机%s（usb=%d, %ums 无 metrics）",
                         s_state.online ? "上线" : "离线",
                         s_state.usb,
                         (unsigned)(now - s_state.last_rx_ms));
            }
        }

        int state_period = ui_state()->telemetry_ms;
        if (state_period < 200) state_period = 200;
        if (state_period > 2000) state_period = 2000;
        if (s_state.online && now - last_state_tx >= (uint32_t)state_period) {
            last_state_tx = now;
            send_state();
        }
    }
}

/* ------------------------------------------------------------------ 串口调试通道
 *
 * 为什么还要一条 UART 通道：
 *   本 demo 板只引出 CH343（UART0 / COM3），ESP32-S3 的原生 USB CDC
 *   在 PC 上**枚举不出来**。而截图与触摸注入的价值恰恰在于"能自动跑"。
 *   所以把 console 这条物理上一定存在的链路也接成命令输入：
 *   凡是 `{...}` 开头的一行就交给同一个 handle_line()。
 *
 * 注意：
 *   · 只读 RX，不碰 console 的 TX（日志照常走 ROM printf）。
 *   · 命令回显（DBG/SHOT）由 UI 任务 printf 到同一路 UART。
 *   · 日志与命令共用一根线，PC 端按行过滤：只认 DBG / SHOTB..SHOTE。
 */
static void uart_dbg_task(void *arg)
{
    (void)arg;

    static char line[HOSTLINK_LINE_MAX];
    size_t len = 0;
    uint8_t buf[256];

    while (1) {
        int n = uart_read_bytes(UART_NUM_0, buf, sizeof(buf), pdMS_TO_TICKS(100));

        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];

            if (c == '\n') {
                if (len > 1) {
                    if (line[len - 1] == '\r') len--;
                    line[len] = '\0';
                    if (line[0] == '{') {
                        handle_line(line);
                    }
                }
                len = 0;
                continue;
            }

            if (len < sizeof(line) - 1) {
                line[len++] = c;
            } else {
                len = 0;        /* 超长脏行：丢弃，重新对齐下一行 */
            }
        }
    }
}

/* CDC ACM Bulk 接收：只负责 OTA 上传的命令/数据（正常页面通信仍走 HID）。 */
static void cdc_rx_task(void *arg)
{
    (void)arg;
    static char line[HOSTLINK_LINE_MAX];
    size_t len = 0;
    uint8_t buf[512];
    while (1) {
        uint32_t avail = tud_cdc_n_available(0);
        if (avail == 0) {
            vTaskDelay(pdMS_TO_TICKS(1));
            if (s_ota_boot_active) {
                uint32_t idle = now_ms() - s_ota_activity_ms;
                if ((s_state.ota_status == 1 && idle > 60000u) ||
                    (s_state.ota_status == 5 && idle > 15000u)) {
                    s_ota_boot_active = false;
                    bsp_hub_quiesce();
                    esp_restart();
                }
            }
            continue;
        }
        if (avail > sizeof(buf)) avail = sizeof(buf);
        int n = (int)tud_cdc_n_read(0, buf, avail);
        for (int i = 0; i < n; i++) {
            char c = (char)buf[i];
            if (c == '\n') {
                if (len > 0) {
                    if (line[len - 1] == '\r') len--;
                    line[len] = '\0';
                    handle_line(line);
                }
                len = 0;
            } else if (len < sizeof(line) - 1) {
                line[len++] = c;
            } else {
                len = 0;
            }
        }
    }
}

/* ------------------------------------------------------------------ 生命周期 */

esp_err_t hostlink_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }

    s_tx_lock = xSemaphoreCreateMutex();
    /* 上一次软件下载可能留下 RTC force-download 位；正常应用启动时清掉，
     * 避免下一次 esp_restart 的下载标志行为不稳定。 */
    REG_WRITE(RTC_CNTL_OPTION1_REG,
              REG_READ(RTC_CNTL_OPTION1_REG) & ~RTC_CNTL_FORCE_DOWNLOAD_BOOT);
    if (s_tx_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool want_ota = ota_boot_requested();
    bool want_cdc = cdc_boot_requested();
    set_ota_boot_request(false);   /* 只对这一次启动生效，失败/重启后自动回到 HID-only */
    set_cdc_boot_request(false);
    s_composite_mode = want_ota || want_cdc;
    s_ota_boot_active = want_ota;
    s_ota_activity_ms = now_ms();
    esp_err_t err = hostlink_usb_init();
    s_usb_err = err;
    if (err == ESP_OK) {
        s_use_tinyusb = true;
        /* 不能在启动阶段等待主机枚举：仅接辅助供电/尚未插电脑时 tud_mounted()
         * 一直是 false，原先等 20 秒才启动 UI，再加上 CH637 上电稳定等待就是
         * 用户看到的约 30 秒开机。TinyUSB 安装成功就立即继续；主机稍后接入时
         * 协议栈会自动挂载，rx_task 照常轮询 tud_mounted()。 */
    }
    if (!s_use_tinyusb) {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        cfg.rx_buffer_size = CONFIG_HOSTLINK_RX_BUF;
        cfg.tx_buffer_size = CONFIG_HOSTLINK_TX_BUF;
        err = usb_serial_jtag_driver_install(&cfg);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "USB 回退驱动安装失败: %s", esp_err_to_name(err));
            vSemaphoreDelete(s_tx_lock);
            s_tx_lock = NULL;
            return err;
        }
    }

    memset(&s_state, 0, sizeof(s_state));
    if (want_ota) {
        s_state.ota_status = 1;
        s_state.ota_progress = 0;
    }
    s_state.usb = hostlink_usb_connected();

    s_inited = true;

    if (xTaskCreate(rx_task, "hostlink_rx", 8192, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "接收任务创建失败");
        s_inited = false;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(cdc_rx_task, "hostlink_cdc", 6144, NULL, 5, NULL) != pdPASS) {
        ESP_LOGW(TAG, "CDC 升级接收任务创建失败");
    }

    /* UART0 调试命令通道：demo 板只有 CH343，没有可枚举的 USB CDC。
     * 这一步让 tools/shot.py、tools/ui_auto_test.py 能真的控制设备。 */
    esp_err_t uerr = uart_driver_install(UART_NUM_0, 4096, 0, 0, NULL, 0);
    if (uerr == ESP_OK || uerr == ESP_ERR_INVALID_STATE) {
        if (xTaskCreate(uart_dbg_task, "uart_dbg", 4096, NULL, 4, NULL) != pdPASS) {
            ESP_LOGW(TAG, "UART 调试任务创建失败");
        } else {
            ESP_LOGI(TAG, "UART0 调试命令通道就绪（console %d bps）",
                     CONFIG_ESP_CONSOLE_UART_BAUDRATE);
        }
    } else {
        ESP_LOGW(TAG, "UART0 驱动安装失败（%s），串口命令通道不可用",
                 esp_err_to_name(uerr));
    }

    ESP_LOGI(TAG, "USB Vendor 链路就绪（TinyUSB 原型），NDJSON 协议 v2");
    return ESP_OK;
}

const hostlink_state_t *hostlink_state(void)
{
    return &s_state;
}

bool hostlink_is_online(void)
{
    if (!s_inited || !s_state.usb || !s_state.has_metrics) {
        return false;
    }
    return (now_ms() - s_state.last_rx_ms) < CONFIG_HOSTLINK_OFFLINE_TIMEOUT_MS;
}

bool hostlink_has_metrics(void)
{
    return s_inited && s_state.has_metrics;
}
