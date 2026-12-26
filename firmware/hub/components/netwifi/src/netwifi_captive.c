/**
 * @file netwifi_captive.c
 * @brief DNS 劫持 + 强制门户探测响应（供 SoftAP 配网使用）
 *
 * 设计取舍（踩过的坑都写在这）：
 *
 * 1) **不用 lwIP 的 DNS 服务器组件**，直接开一个 UDP socket 手搓应答。
 *    理由：lwIP 的 dns 是"客户端"，DHCP server 才是服务端组件；要劫持必须自己应答。
 *    报文很小（问题段 + 一条 A 记录），手搓比引入额外组件更可控。
 *
 * 2) **必须原样回显问题段**，并且 ID 一致。很多手机（iOS）对 ID 或 QNAME 大小写
 *    做过校验，凭空构造会被丢弃，表现就是"DNS 超时 → 判定无网络"。
 *
 * 3) **ARCOUNT 必须清零**。查询里带的 EDNS0 OPT 记录不能回显，否则部分解析器
 *    会认为答复畸形。
 *
 * 4) **AAAA / HTTPS(SVCB) / 其它类型答 NOERROR + 0 答案**。iOS 和 Android 会同时
 *    发 A 和 AAAA；AAAA 若答成 AP 的 IPv4（类型不匹配）会被判非法，整个应答被丢弃。
 *    答"NODATA" 后客户端会回落到 A 记录，这是标准行为。
 *
 * 5) **只应答与 AP 同一 /24 的源**。设成 APSTA 时 ESP32 自己也在用 lwIP 的 DNS 客户端，
 *    把 0.0.0.0:53 上收到的任何报文都回 192.168.4.1 有把自身解析搞乱的风险。
 *
 * 6) TTL 给 60s 而不是 0：TTL=0 会让部分系统每次连接都重新查，配网页面加载变慢；
 *    但太长又会在配网结束后残留错误解析，60s 是常见折中。
 */

#include "netwifi_captive.h"
#include "netwifi_dns.h"

#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "captive";

#define DNS_PORT      53
#define DNS_PKT_MAX   512

static TaskHandle_t   s_task;
static volatile bool  s_run;
static uint32_t       s_ap_ip;                 /* host 字节序 */
static char           s_portal_url[48] = "http://192.168.4.1/";

/* ---------- DNS 任务 ---------- */

static void dns_task(void *arg)
{
    (void)arg;
    uint8_t qbuf[DNS_PKT_MAX];
    uint8_t rbuf[DNS_PKT_MAX];

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket 失败: errno=%d", errno);
        goto out;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(DNS_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "bind :%d 失败: errno=%d（80/443 之外的端口被占用？）", DNS_PORT, errno);
        close(sock);
        goto out;
    }
    /* 1s 超时，让任务能被停止标志唤醒；不能用无穷阻塞 */
    struct timeval tv = { .tv_sec = 1, .tv_usec = 0 };
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    ESP_LOGI(TAG, "DNS 劫持已启动：所有 A 查询 → %d.%d.%d.%d",
             (int)(s_ap_ip >> 24) & 0xFF, (int)(s_ap_ip >> 16) & 0xFF,
             (int)(s_ap_ip >> 8) & 0xFF, (int)s_ap_ip & 0xFF);

    while (s_run) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int n = recvfrom(sock, qbuf, sizeof(qbuf), 0,
                         (struct sockaddr *)&from, &flen);
        if (n <= 0) continue;                        /* 超时或错误，回到循环顶部 */

        /* 只服务 AP 网段；STA 侧与其它接口的报文直接丢 */
        uint32_t src = ntohl(from.sin_addr.s_addr);
        if ((src & 0xFFFFFF00u) != (s_ap_ip & 0xFFFFFF00u)) continue;

        int m = netwifi_dns_build_reply(qbuf, n, rbuf, sizeof(rbuf), s_ap_ip);
        if (m > 0) sendto(sock, rbuf, (size_t)m, 0,
                          (struct sockaddr *)&from, flen);
    }

    close(sock);
out:
    s_task = NULL;
    vTaskDelete(NULL);
}

/* ---------- 对外接口 ---------- */

esp_err_t netwifi_captive_start(esp_ip4_addr_t ap_ip, const char *portal_url)
{
    if (s_task) return ESP_OK;
    s_ap_ip = ntohl(ap_ip.addr);
    if (portal_url && portal_url[0]) {
        snprintf(s_portal_url, sizeof(s_portal_url), "%s", portal_url);
        s_portal_url[sizeof(s_portal_url) - 1] = '\0';
    }
    s_run = true;
    /* 3KB：两个 512B 报文缓冲 + 调用链余量；DNS 应答必须及时，给足栈避免丢包 */
    if (xTaskCreate(dns_task, "dns_hijack", 3072, NULL, 4, &s_task) != pdPASS) {
        s_run = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void netwifi_captive_stop(void)
{
    if (!s_task) return;
    s_run = false;
    /* 任务自身最多 1s 后看到标志退出；这里不 join，避免在 httpd/事件任务里阻塞 */
    for (int i = 0; i < 30 && s_task; i++) vTaskDelay(pdMS_TO_TICKS(100));
    if (s_task) {                      /* 兜底：任务卡住就强删，避免下次 start 起不来 */
        TaskHandle_t t = s_task;
        s_task = NULL;
        vTaskDelete(t);
        ESP_LOGW(TAG, "DNS 任务未按时退出，已强制删除");
    }
    ESP_LOGI(TAG, "DNS 劫持已停止");
}

esp_err_t netwifi_captive_probe_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", s_portal_url);
    /* 探测结果绝不能被缓存，否则系统下次连上会直接认为"有网" */
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}
