/**
 * @file dsh_status.c
 * @brief Receives DSH work status UDP heartbeats and exposes a UI snapshot.
 *
 * Wire contract (v1):
 *   HUB -> plugin (when offline): {"t":"dsh_query","v":1} broadcast :19821
 *   plugin -> HUB: {"t":"dsh_status","v":1,"working":true,
 *                   "active":1,"live":2,"seq":42} every 1 s, and as reply
 *
 * Status is intentionally ephemeral: it lives only in RAM and disappears on
 * reboot. No DSH credentials, prompts or session content are involved.
 */
#include "dsh_status.h"
#include "dsh_status_wire.h"

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

static const char *TAG = "dsh_status";

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static dsh_status_snapshot_t s_snapshot;
static bool s_started;

static uint32_t dsh_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void dsh_status_get(dsh_status_snapshot_t *out)
{
    if (!out) return;
    portENTER_CRITICAL(&s_lock);
    *out = s_snapshot;
    portEXIT_CRITICAL(&s_lock);
}

static int dsh_open_socket(void)
{
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "UDP socket create failed: errno=%d", errno);
        return -1;
    }

    int yes = 1;
    (void)setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    (void)setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    struct timeval timeout = { .tv_sec = 0, .tv_usec = 500000 };
    (void)setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DSH_STATUS_UDP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        ESP_LOGE(TAG, "UDP port %d bind failed: errno=%d", DSH_STATUS_UDP_PORT, errno);
        close(sock);
        return -1;
    }
    return sock;
}

static void dsh_send_query(int sock)
{
    static const char query[] = "{\"t\":\"dsh_query\",\"v\":1}";
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(DSH_STATUS_UDP_PORT);

    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (!sta || esp_netif_get_ip_info(sta, &info) != ESP_OK || info.ip.addr == 0) {
        return;   /* Wi-Fi STA has no IPv4 yet; the next loop tries again. */
    }

    dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    (void)sendto(sock, query, sizeof(query) - 1, 0,
                 (struct sockaddr *)&dst, sizeof(dst));

    /* Most Wi-Fi routers forward subnet-directed broadcasts more reliably
     * than the limited 255.255.255.255 address, so send both. */
    uint32_t directed = info.ip.addr | ~info.netmask.addr;
    if (directed != info.ip.addr && directed != 0xFFFFFFFFu) {
        dst.sin_addr.s_addr = directed;
        (void)sendto(sock, query, sizeof(query) - 1, 0,
                     (struct sockaddr *)&dst, sizeof(dst));
    }
}

static void dsh_status_task(void *arg)
{
    (void)arg;
    int sock = -1;
    uint32_t last_query_ms = 0;
    bool last_online = false;
    bool last_working = false;
    uint8_t last_active = 0;

    while (1) {
        if (sock < 0) {
            sock = dsh_open_socket();
            if (sock < 0) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            last_query_ms = 0;
            ESP_LOGI(TAG, "listening on UDP %d (DSH heartbeat + discovery)", DSH_STATUS_UDP_PORT);
        }

        dsh_status_snapshot_t cur;
        dsh_status_get(&cur);
        uint32_t now = dsh_now_ms();
        if (!cur.online &&
            (last_query_ms == 0 || (uint32_t)(now - last_query_ms) >= DSH_STATUS_QUERY_GAP_MS)) {
            dsh_send_query(sock);
            last_query_ms = now;
        }

        uint8_t buf[512];
        struct sockaddr_in remote;
        socklen_t remote_len = sizeof(remote);
        int n = recvfrom(sock, buf, sizeof(buf) - 1, 0,
                         (struct sockaddr *)&remote, &remote_len);
        if (n > 0) {
            buf[n] = '\0';
            dsh_status_wire_t report;
            if (remote.sin_port == htons(DSH_STATUS_UDP_PORT) &&
                dsh_status_wire_parse((const char *)buf, &report)) {
                now = dsh_now_ms();
                portENTER_CRITICAL(&s_lock);
                s_snapshot.online = true;
                s_snapshot.working = report.working;
                s_snapshot.active = report.active;
                s_snapshot.live = report.live;
                s_snapshot.seq = report.seq;
                s_snapshot.updated_ms = now;
                portEXIT_CRITICAL(&s_lock);
            }
        } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            ESP_LOGW(TAG, "UDP receive failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(200));
        }

        dsh_status_get(&cur);
        now = dsh_now_ms();
        if (cur.online && (uint32_t)(now - cur.updated_ms) >= DSH_STATUS_FRESH_MS) {
            portENTER_CRITICAL(&s_lock);
            if (s_snapshot.online &&
                (uint32_t)(now - s_snapshot.updated_ms) >= DSH_STATUS_FRESH_MS) {
                s_snapshot.online = false;
                s_snapshot.working = false;
                s_snapshot.active = 0;
                s_snapshot.live = 0;
            }
            portEXIT_CRITICAL(&s_lock);
            dsh_status_get(&cur);
        }

        if (cur.online != last_online ||
            (cur.online && (cur.working != last_working || cur.active != last_active))) {
            if (cur.online) {
                ESP_LOGI(TAG, "DSH %s: active=%u live=%u seq=%u",
                         cur.working ? "working" : "idle",
                         (unsigned)cur.active, (unsigned)cur.live, (unsigned)cur.seq);
            } else {
                ESP_LOGI(TAG, "DSH offline (no heartbeat for %d ms)", DSH_STATUS_FRESH_MS);
            }
            last_online = cur.online;
            last_working = cur.working;
            last_active = cur.active;
        }
    }
}

esp_err_t dsh_status_init(void)
{
    if (s_started) return ESP_OK;
    s_started = true;
    if (xTaskCreate(dsh_status_task, "dsh_status", 4096, NULL, 3, NULL) != pdPASS) {
        s_started = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
