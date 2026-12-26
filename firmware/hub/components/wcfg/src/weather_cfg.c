/**
 * @file weather_cfg.c
 * @brief apihz 凭据的 NVS 持久化 + 脱敏
 *
 * NVS 布局（独立命名空间，不和 netwifi / wol 混在一起，便于单独清除）：
 *   命名空间 "weather"
 *     "api_id"   8 位十进制数字
 *     "api_key"  20~32 位字母数字
 *
 * 为什么不用 Kconfig：
 *   凭据属于用户数据，改一次不该让用户重新编译固件。而且 Kconfig 的字符串会
 *   明文进 sdkconfig 与固件二进制，仓库一旦公开就泄露了。
 *
 * 为什么不做成可编译进 NVS 的默认值：
 *   量产批次共用同一固件，如果固件里烘了 id/key，所有设备都共用一份配额，
 *   10 次/分钟的限额会被瞬间打满。每个设备必须各自配置。
 */

#include "weather_cfg.h"

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs_flash.h"

static const char *TAG = "wcfg";

#define NVS_NS  "weather"
#define K_ID    "api_id"
#define K_KEY   "api_key"

/* 缓存：读 NVS 后驻留内存，HTTP 请求不必每次都开 NVS（那是 flash 操作，慢） */
static char s_id[WCFG_ID_MAX];
static char s_key[WCFG_KEY_MAX];
static SemaphoreHandle_t s_lock;

static void lock(void)   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

/* ---------------- 格式校验 ---------------- */

/* id：必须 8 位十进制数字。apihz 的用户 ID 就是 8 位，
 * 放宽到"1~8 位"会让 7 位的错值也通过、请求时才 400，用户白等一轮。 */
static bool valid_id(const char *s)
{
    int n = (int)strlen(s);
    if (n != 8) return false;
    for (int i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

/* key：20~32 位，只允许 ASCII 字母与数字。
 * 实测 apihz key 形如 "15he5h15ty854j5sr152hs2"（21 位小写字母+数字）。
 * 不允许 '-'、'_' 等符号：官方文档没出现过，且参数直接拼进 URL，
 * 出现符号还得额外处理编码，不如从源头拒绝。 */
static bool valid_key(const char *s)
{
    int n = (int)strlen(s);
    if (n < 20 || n > 32) return false;
    for (int i = 0; i < n; i++) {
        char c = s[i];
        bool alnum = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!alnum) return false;
    }
    return true;
}

/* ---------------- 脱敏 ---------------- */

/* 只保留前 3 位 + "…"。3 位不足以反推出完整凭据，又能让用户认出"是不是我那一串"。
 *
 * ⚠ 调用方给的 cap 必须 >= 6：未配置时要写 "(未配置)"（UTF-8 下是
 * 3+3+3+1 = 10 字节 + '\0' = 11）。之前 key 的 buf 只有 8 字节，
 * -Og 不检查、-O2 的 -Wformat-truncation 直接报出来 —— 那会显示成
 * 一串截断的乱码。这里对 cap 做兜底，避免以后再被传错。 */
static void mask_into(char *out, size_t cap, const char *src)
{
    if (!out || cap == 0) return;
    if (!src || !src[0]) {
        if (cap >= 12) snprintf(out, cap, "(未配置)");
        else           snprintf(out, cap, "未配置");
        return;
    }
    if (cap >= 5) snprintf(out, cap, "%.3s…", src);
    else          snprintf(out, cap, "%.*s", (int)(cap - 1), src);
}

const char *wcfg_id_masked(void)
{
    static char buf[WCFG_ID_MAX];
    lock();
    mask_into(buf, sizeof(buf), s_id);
    unlock();
    return buf;
}

const char *wcfg_key_masked(void)
{
    /* 注意：这里用独立 static，不能和 id 共用一个缓冲 —— 
     * 屏上那行会同时显示 id 和 key 的脱敏串，共用会被后一次调用覆盖。 */
    /* 8 字节装不下 "(未配置)"（UTF-8 需 11 字节），扩到 16。
     * 正常情况只用到 "abc…" 4 字节 + '\0'，多出的空间不影响屏上宽度。 */
    static char buf[16];
    lock();
    mask_into(buf, sizeof(buf), s_key);
    unlock();
    return buf;
}

/* ---------------- 写入 ---------------- */

const char *wcfg_result_str(wcfg_result_t r)
{
    switch (r) {
    case WCFG_OK:             return "已保存";
    case WCFG_ERR_ID_FORMAT:  return "用户ID 必须是 8 位数字";
    case WCFG_ERR_KEY_FORMAT: return "秘钥必须是 20~32 位字母或数字";
    case WCFG_ERR_ID_EMPTY:   return "用户ID 不能为空";
    case WCFG_ERR_KEY_EMPTY:  return "秘钥不能为空";
    default:                  return "配置有误";
    }
}

static esp_err_t nvs_write_str(const char *k, const char *v)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;

    if (v && v[0]) err = nvs_set_str(h, k, v);
    else           err = nvs_erase_key(h, k);   /* 空串 = 清除这个 key */
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;   /* 本来就没有，视为成功 */

    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

wcfg_result_t wcfg_set(const char *id, const char *key)
{
    if (!id)  id  = "";
    if (!key) key = "";

    /* 全空 = 清除配置，合法 */
    if (!id[0] && !key[0]) {
        esp_err_t err = wcfg_clear();
        return err == ESP_OK ? WCFG_OK : WCFG_ERR_ID_FORMAT;   /* 失败时给个通用错误 */
    }

    if (!id[0])  return WCFG_ERR_ID_EMPTY;
    if (!key[0]) return WCFG_ERR_KEY_EMPTY;
    if (!valid_id(id))   return WCFG_ERR_ID_FORMAT;
    if (!valid_key(key)) return WCFG_ERR_KEY_FORMAT;

    esp_err_t e1 = nvs_write_str(K_ID, id);
    esp_err_t e2 = nvs_write_str(K_KEY, key);
    if (e1 != ESP_OK || e2 != ESP_OK) {
        ESP_LOGE(TAG, "写 NVS 失败: id=%s key=%s", esp_err_to_name(e1), esp_err_to_name(e2));
        return WCFG_ERR_ID_FORMAT;      /* 通用失败 */
    }

    lock();
    snprintf(s_id, sizeof(s_id), "%s", id);
    snprintf(s_key, sizeof(s_key), "%s", key);
    s_id[sizeof(s_id) - 1]   = '\0';
    s_key[sizeof(s_key) - 1] = '\0';
    unlock();

    ESP_LOGI(TAG, "apihz 凭据已更新：id=%s key=%s", wcfg_id_masked(), wcfg_key_masked());
    return WCFG_OK;
}

esp_err_t wcfg_clear(void)
{
    esp_err_t e1 = nvs_write_str(K_ID, "");
    esp_err_t e2 = nvs_write_str(K_KEY, "");

    lock();
    s_id[0]  = '\0';
    s_key[0] = '\0';
    unlock();

    ESP_LOGW(TAG, "apihz 凭据已清除");
    return (e1 == ESP_OK && e2 == ESP_OK) ? ESP_OK : ESP_FAIL;
}

/* ---------------- 读取 / 初始化 ---------------- */

const char *wcfg_id(void)
{
    /* 返回内部数组地址。调用方只读、立即使用；
     * 若需跨调用持有请自己拷贝 —— 配置可能在别的任务里被改。 */
    return s_id;
}

const char *wcfg_key(void)
{
    return s_key;
}

bool wcfg_configured(void)
{
    lock();
    bool ok = (s_id[0] != '\0' && s_key[0] != '\0');
    unlock();
    return ok;
}

esp_err_t wcfg_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();

    s_id[0]  = '\0';
    s_key[0] = '\0';

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* 命名空间还不存在（从未配置过）：这是正常情况，不是错误 */
        ESP_LOGI(TAG, "尚未配置 apihz 凭据（天气功能将显示未配置）");
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 打开失败: %s（天气功能降级）", esp_err_to_name(err));
        return err;
    }

    size_t len = sizeof(s_id);
    if (nvs_get_str(h, K_ID, s_id, &len) != ESP_OK) s_id[0] = '\0';

    len = sizeof(s_key);
    if (nvs_get_str(h, K_KEY, s_key, &len) != ESP_OK) s_key[0] = '\0';

    nvs_close(h);

    if (s_id[0] && s_key[0]) {
        ESP_LOGI(TAG, "已加载 apihz 凭据：id=%s key=%s", wcfg_id_masked(), wcfg_key_masked());
    } else {
        ESP_LOGI(TAG, "凭据不完整（id=%s key=%s），天气功能不可用",
                 s_id[0] ? "有" : "无", s_key[0] ? "有" : "无");
    }
    return ESP_OK;
}
