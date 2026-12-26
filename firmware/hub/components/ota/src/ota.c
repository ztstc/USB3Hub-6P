/**
 * @file ota.c
 * @brief OTA 实现：拉 manifest → 比版本 → https_ota 下载 → 重启
 *
 * 设计取舍：
 *  - 用 esp_https_ota 而不是手写 esp_ota_write：分区选择、镜像头校验、
 *    写失败回滚它都做掉了，自己写容易漏。
 *  - manifest 里带 sha256 仅作展示/日志；真正的完整性由 HTTPS + 镜像描述符
 *    里的 SHA256 保证（引导器启动前会校验）。
 *  - 状态只用一个静态结构 + 互斥锁，UI 每 200ms 读一次，不订阅事件。
 */

#include "ota.h"
#include "bsp_hub.h"

#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_crt_bundle.h"
#include "ota_channel.h"

static const char *TAG = "ota";

#ifndef CONFIG_OTA_MANIFEST_URL
#define CONFIG_OTA_MANIFEST_URL "https://raw.githubusercontent.com/ztstc/USB3Hub-6P/main"
#endif

/**
 * 实际使用的 manifest 地址。
 *
 * 为什么不直接用 CONFIG_OTA_MANIFEST_URL：
 *   两个版本共用一份源码，只是板型不同。如果让用户手动改 URL，
 *   "忘了改" 会变成把 demo 通道指给正式板 —— 而那种错只会表现为
 *   "升级后电流变假了"，很难联想到是因为链接没改。
 *
 * 做法：约定仓库里固定两个子目录 hub/ 与 demo/，
 * 配置项只写**基础地址 + 子目录**，运行时拼成完整 URL。
 * 这样切换通道只需要保证 CONFIG_OTA_CHANNEL_SUBDIR 与板型一致 ——
 * 而它也有默认值（hub），demo 板在 sdkconfig.defaults 里被覆盖成 demo。
 */
static const char *manifest_url(void)
{
    /* CONFIG_OTA_MANIFEST_URL 只填**基础地址**（形如 .../main），
     * 这里按板型补上通道目录，组成完整 URL。
     *
     * 为什么不把完整路径写进配置、也不给"通道"下拉项：
     *   多一个能配错的地方。把完整路径写成 /hub/… 而装在 demo 板上，
     *   设备会去装正式版固件 —— 屏上完全看不出异常（能开机、能滑动），
     *   只是电流变假了，排查成本极高。
     *   板型是从硬件配置推导的，不可能与实物不符；用它补通道，
     *   这类错就不可能发生。
     */
    static char buf[256];

#ifdef CONFIG_BSP_BOARD_OSPTEK
    const char *ch = "demo";
#else
    const char *ch = "hub";
#endif

    if (!ota_manifest_url(CONFIG_OTA_MANIFEST_URL, ch, buf, sizeof(buf))) {
        ESP_LOGW(TAG, "manifest 地址拼装失败，原样使用配置值：%s",
                 CONFIG_OTA_MANIFEST_URL);
        return CONFIG_OTA_MANIFEST_URL;
    }
    return buf;
}

/* TAG 提前到这里：manifest_url() 在文件前部就要用它。
 * （原来定义在中间，导致前面的函数拿不到。） */

#define MANIFEST_MAX   1024
#define OTA_TASK_STACK 8192

static ota_info_t        s_info;
static SemaphoreHandle_t s_lock;

/*
 * s_busy 防重入。
 *
 * 原来写的是 `if (s_busy) return; s_busy = true;` —— 这是"检查后再设置"，
 * 两个调用方同时进入时都能通过检查（典型 TOCTOU 竞态）。
 * 现在只有 UI 与 lifecycle 两个调用方，且 lifecycle 间隔 24h，撞上的概率很低，
 * 但这属于"概率低、一旦发生就是两个任务同时写 flash"的等级，必须修。
 *
 * 改成 C11 原子比较交换（atomic_compare_exchange_strong）：一步完成"比较+写"，
 * 不需要额外加锁，也没有临界区。s_busy 必须是 _Atomic 类型语义才正确。
 */
static atomic_bool       s_busy;

/* 尝试独占：成功返回 true（调用方负责在任务结束时释放） */
static bool busy_try_acquire(void)
{
    bool expected = false;
    return atomic_compare_exchange_strong(&s_busy, &expected, true);
}

static void busy_release(void)
{
    atomic_store(&s_busy, false);
}

/* check_task 解析出的下载地址与镜像大小，留给 install_task 用 */
static char s_pending_url[192];
static int  s_pending_size;      /* 0 表示 manifest 未提供 */

#define PROGRESS_UNKNOWN (-1)    /* 服务器用 chunked 编码，拿不到总大小 */

/* ---------------- 状态读写 ---------------- */

static void info_lock(void)   { if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY); }
static void info_unlock(void) { if (s_lock) xSemaphoreGive(s_lock); }

static void set_state(ota_state_t st, const char *err)
{
    info_lock();
    s_info.state = st;
    if (err) {
        snprintf(s_info.err, sizeof(s_info.err), "%s", err);
    } else {
        s_info.err[0] = '\0';
    }
    info_unlock();
}

static void set_progress(int pct)
{
    info_lock();
    s_info.progress = pct;
    info_unlock();
}

const ota_info_t *ota_get_info(void) { return &s_info; }

/* ---------------- 版本比较（x.y.z，够用） ---------------- */

static int ver_cmp(const char *a, const char *b)
{
    int na = 0, nb = 0;
    while (*a || *b) {
        int va = 0, vb = 0;
        while (*a >= '0' && *a <= '9') va = va * 10 + (*a++ - '0');
        while (*b >= '0' && *b <= '9') vb = vb * 10 + (*b++ - '0');
        if (va != vb) return va > vb ? 1 : -1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        na++; nb++;
        if (na > 4) break;
    }
    return 0;
}

/* ---------------- manifest ---------------- */

typedef struct {
    char version[32];
    char url[192];
    char notes[80];
    char project[32];   /* 固件归属，必须与本机 project_name 一致 */
    int  size;          /* 固件字节数，可选；用于服务器 chunked 时算进度 */
} manifest_t;

static esp_err_t http_get(const char *url, char *buf, int cap, int *out_len,
                          const char *accept)
{
    esp_http_client_config_t cfg = {
        .url               = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms        = 8000,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return ESP_FAIL;

    esp_http_client_set_method(c, HTTP_METHOD_GET);
    esp_http_client_set_header(c, "Accept", accept ? accept : "application/json");
    esp_http_client_set_header(c, "User-Agent", "usbhub-ota/1");

    esp_err_t err = esp_http_client_open(c, 0);
    if (err != ESP_OK) { esp_http_client_cleanup(c); return err; }

    /* esp_http_client_open() 只建立连接/发请求，**不会读响应头**。
     * 不调用 fetch_headers 时 get_status_code() 还是 0，read() 也读不到 body，
     * 表现就是“服务器明明返回 200，设备却报 HTTP 0”。 */
    int content_length = esp_http_client_fetch_headers(c);
    bool chunked = esp_http_client_is_chunked_response(c);
    if (content_length < 0 && !chunked) {
        ESP_LOGW(TAG, "fetch_headers failed (%d)", content_length);
        esp_http_client_cleanup(c);
        return ESP_ERR_INVALID_RESPONSE;
    }

    int total = 0;
    while (total < cap - 1) {
        int n = esp_http_client_read(c, buf + total, cap - 1 - total);
        if (n <= 0) break;
        total += n;
    }
    buf[total] = '\0';

    int status = esp_http_client_get_status_code(c);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);

    if (status != 200) {
        ESP_LOGW(TAG, "HTTP %d for %s", status, url);
        return ESP_ERR_INVALID_RESPONSE;
    }
    if (out_len) *out_len = total;
    return ESP_OK;
}

/**
 * 从 JSON 文本里取 "key":"value" 的字符串值。
 * IDF 6.0 起 cJSON 不再是内置组件，而 manifest 只有三个固定字段，
 * 为此拉一个依赖不值得——这里做一个只认字符串值的最小实现。
 */
static bool json_str(const char *js, const char *key, char *out, int cap)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);

    const char *p = strstr(js, pat);
    if (!p) return false;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;

    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) {          /* 跳过转义 */
            p++;
            out[n++] = *p++;
        } else {
            out[n++] = *p++;
        }
    }
    out[n] = '\0';
    return n > 0;
}

/** 取 "key":1234 的整数值；只认非负十进制，字段缺失返回 0 */
static int json_int(const char *js, const char *key)
{
    char pat[32];
    snprintf(pat, sizeof(pat), "\"%s\"", key);

    const char *p = strstr(js, pat);
    if (!p) return 0;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;

    int v = 0, n = 0;
    while (*p >= '0' && *p <= '9') { v = v * 10 + (*p++ - '0'); n++; }
    return n ? v : 0;
}

static esp_err_t fetch_manifest(manifest_t *m)
{
    char *buf = malloc(MANIFEST_MAX);
    if (!buf) return ESP_ERR_NO_MEM;

    esp_err_t err = http_get(manifest_url(), buf, MANIFEST_MAX, NULL, NULL);
    if (err != ESP_OK) { free(buf); return err; }

    bool ok = json_str(buf, "version", m->version, sizeof(m->version))
           && json_str(buf, "url",     m->url,     sizeof(m->url));
    if (ok) {
        json_str(buf, "notes",   m->notes,   sizeof(m->notes));
        json_str(buf, "project", m->project, sizeof(m->project));
        m->size = json_int(buf, "size");
    }

    free(buf);
    if (!ok) { ESP_LOGW(TAG, "manifest 缺少 version/url 字段"); return ESP_ERR_INVALID_ARG; }
    return ESP_OK;
}

/* ---------------- 下载 ---------------- */

static esp_err_t do_download(const char *url)
{
    esp_http_client_config_t http = {
        .url               = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms        = 20000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t cfg = { .http_config = &http };

    esp_https_ota_handle_t h = NULL;
    esp_err_t err = esp_https_ota_begin(&cfg, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_begin: %s", esp_err_to_name(err));
        return err;
    }

    /* IDF 6.0 起 esp_app_desc_t 已没有 image_len 成员。镜像总大小改由
     * esp_https_ota_get_image_size() 从 HTTP Content-Length 取（begin 内部
     * 已经读好 header）；服务器用 chunked 编码时它返回 -1，这时退回
     * manifest 里的 size 字段；两者都拿不到就把进度标为"未知"，
     * UI 显示不确定进度条，而不是一个乱跳的百分比。 */
    int total = esp_https_ota_get_image_size(h);
    if (total <= 0 && s_pending_size > 0) total = s_pending_size;

    esp_app_desc_t desc;
    if (esp_https_ota_get_img_desc(h, &desc) == ESP_OK) {
        ESP_LOGI(TAG, "目标版本 %s，镜像 %d 字节", desc.version, total);
    }

    if (total <= 0) set_progress(PROGRESS_UNKNOWN);

    while (1) {
        err = esp_https_ota_perform(h);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) break;

        if (total > 0) {
            int done = esp_https_ota_get_image_len_read(h);
            if (done > 0) {
                int pct = done * 100 / total;
                if (pct > 99) pct = 99;      /* 100 留到 finish 成功后 */
                set_progress(pct);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(20));   /* 让出 CPU，别把 UI 挤死 */
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "下载失败: %s", esp_err_to_name(err));
        esp_https_ota_abort(h);
        return err;
    }
    if (!esp_https_ota_is_complete_data_received(h)) {
        esp_https_ota_abort(h);
        return ESP_ERR_INVALID_SIZE;
    }

    err = esp_https_ota_finish(h);       /* 这里会写 boot 分区并切 otadata */
    return err;
}

/* ---------------- 任务 ---------------- */

static void check_task(void *arg)
{
    (void)arg;
    set_state(OTA_ST_CHECKING, NULL);

    manifest_t m = { 0 };
    esp_err_t err = fetch_manifest(&m);
    if (err != ESP_OK) {
        set_state(OTA_ST_FAILED, "检查失败：网络或服务器");
        busy_release();
        vTaskDelete(NULL);
        return;
    }

    info_lock();
    /* 用 snprintf 而不是 strncpy：
     * ① strncpy 的 sizeof-1 写法会让 -Wstringop-truncation 认为"可能丢数据"（-O2 下是 error）；
     * ② 这里的目标字段本就是固定小缓冲，截断是**预期行为**（版本号/说明文字过长就砍掉），
     *    snprintf 会把"截断"表达成显式语义，编译器和人都不会误解。
     * ③ strncpy 还有个坑：源串短于目标时会把剩余字节全填 '\0'，白做无用功。 */
    snprintf(s_info.new_ver, sizeof(s_info.new_ver), "%s", m.version);
    snprintf(s_info.notes,   sizeof(s_info.notes),   "%s", m.notes);
    info_unlock();

    /* ---- 通道护栏：project 必须与本机一致 ----
     *
     * 为什么要在装之前拦一道：
     *   hub（正式版，有 INA3221+CH637）和 demo（演示版，数据是生成的）
     *   能力完全不同，但**版本号体系是共用的**。
     *   如果两条通道的 manifest URL 贴错（人工操作很容易发生），
     *   设备会把 demo 固件装到正式板上 —— 结果是"能开机、能滑动、
     *   但电流全是假的"。这种故障排查成本极高：屏幕看着完全正常。
     *
     * project 为空是允许的（老版本 manifest 没有这个字段），
     * 只在新 manifest 带字段时才校验。这样不会把既有部署弄坏。 */
    {
        const esp_app_desc_t *d = esp_app_get_description();
        const char *self_name = d ? d->project_name : "";

        if (m.project[0] && self_name[0] &&
            strcmp(m.project, self_name) != 0) {
            ESP_LOGE(TAG, "拒绝安装：通道不符（manifest project=%s，本机=%s）",
                     m.project, self_name);
            set_state(OTA_ST_FAILED, "固件版本类型不匹配");
            busy_release();
            return;
        }
        if (m.project[0]) {
            ESP_LOGI(TAG, "通道校验通过（project=%s）", m.project);
        }
    }

    if (ver_cmp(m.version, s_info.cur_ver) > 0) {
        ESP_LOGI(TAG, "发现新版本 %s（当前 %s）", m.version, s_info.cur_ver);
        set_state(OTA_ST_AVAILABLE, NULL);
        /* URL / size 缓存给 install_task 用 */
        /* URL 截断会导致下载失败，所以这里更要看清长度：超长直接判失败，
         * 而不是截一半去下载（那只会拿到 404/空文件，现象更难查）。 */
        if (strlen(m.url) >= sizeof(s_pending_url)) {
            set_state(OTA_ST_FAILED, "服务器地址过长");
            busy_release();
            return;
        }
        snprintf(s_pending_url, sizeof(s_pending_url), "%s", m.url);
        s_pending_size = m.size;
    } else {
        ESP_LOGI(TAG, "已是最新 %s", s_info.cur_ver);
        s_pending_url[0] = '\0';
        s_pending_size = 0;
        set_state(OTA_ST_UP_TO_DATE, NULL);
    }
    busy_release();
    vTaskDelete(NULL);
}

static void install_task(void *arg)
{
    (void)arg;
    set_progress(0);
    set_state(OTA_ST_DOWNLOADING, NULL);

    esp_err_t err = do_download(s_pending_url);
    if (err != ESP_OK) {
        set_state(OTA_ST_FAILED, "下载或校验失败");
        busy_release();
        vTaskDelete(NULL);
        return;
    }

    set_progress(100);
    set_state(OTA_ST_REBOOT, NULL);
    ESP_LOGI(TAG, "新固件已写入，3 秒后重启");
    bsp_hub_quiesce();
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();                       /* 不返回 */
}

/* ---------------- 对外 ---------------- */

esp_err_t ota_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();

    memset(&s_info, 0, sizeof(s_info));
    const esp_app_desc_t *d = esp_app_get_description();
    snprintf(s_info.cur_ver, sizeof(s_info.cur_ver), "%s", d->version);
    s_info.state = OTA_ST_IDLE;

    ESP_LOGI(TAG, "当前固件 %s，manifest %s", s_info.cur_ver, manifest_url());
    return ESP_OK;
}

void ota_check_async(void)
{
    if (!busy_try_acquire()) return;          /* 已有任务在跑，直接忽略 */
    if (xTaskCreate(check_task, "ota_chk", OTA_TASK_STACK, NULL, 3, NULL) != pdPASS) {
        busy_release();
        set_state(OTA_ST_FAILED, "任务创建失败");
    }
}

void ota_install_async(void)
{
    if (!busy_try_acquire()) return;          /* 已有任务在跑 */
    if (s_info.state != OTA_ST_AVAILABLE) {
        busy_release();                       /* 状态不对也要把标志还回去 */
        return;
    }

    /* check_task 里把 URL 存在 s_pending_url，这里直接读 */
    if (s_pending_url[0] == '\0') {
        set_state(OTA_ST_FAILED, "缺少下载地址");
        return;
    }
    if (xTaskCreate(install_task, "ota_inst", OTA_TASK_STACK, NULL, 3, NULL) != pdPASS) {
        busy_release();
        set_state(OTA_ST_FAILED, "任务创建失败");
    }
}

void ota_mark_valid(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(run, &st) != ESP_OK) return;

    if (st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "新固件自检通过，已取消回滚%s",
                 err == ESP_OK ? "" : "（失败，下次上电将回滚）");
    }
}

bool ota_pending_verify(void)
{
    const esp_partition_t *run = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (!run || esp_ota_get_state_partition(run, &st) != ESP_OK) return false;
    return st == ESP_OTA_IMG_PENDING_VERIFY;
}
