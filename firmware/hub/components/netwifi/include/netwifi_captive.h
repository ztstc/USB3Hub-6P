#pragma once
/**
 * @file netwifi_captive.h
 * @brief 配网热点里的「强制门户」支撑件：DNS 劫持 + 各系统探测响应
 *
 * 为什么需要它：
 *   手机/PC 连上 SoftAP 后，系统后台会先做"能不能上网"的探测：
 *     Android  http://connectivitycheck.gstatic.com/generate_204   期望 204
 *     iOS/macOS http://captive.apple.com/hotspot-detect.html        期望正文 "Success"
 *     Windows  http://www.msftconnecttest.com/connecttest.txt       期望正文 "Microsoft Connect Test"
 *   探测之前还要先解析域名。若热点不给 DNS，探测在第一步就失败，系统只会报
 *   "无法连接互联网"，**不会**弹配网页面。
 *
 *   所以这里做两件事：
 *   1) 在 53 端口起一个极简 DNS：把客户端的**所有** A 记录查询都答成 AP 自己的 IP，
 *      AAAA/其它类型答 NODATA（让客户端回落到 A）。
 *   2) 给上面那些探测路径返回 302 到配网页，触发系统自动弹出浏览器（Captive Portal）。
 *
 * 只服务于 AP 网段（与 AP 同一 /24）的查询，避免干扰 STA 侧正常上网。
 */

#include <stdbool.h>
#include "esp_err.h"
#include "esp_netif_ip_addr.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 启动 DNS 劫持任务。
 * @param ap_ip      SoftAP 的 IPv4（默认 192.168.4.1），所有域名都答成它
 * @param portal_url 配网页完整 URL，例如 "http://192.168.4.1/"
 * @note 需要 WiFi 已进入 AP 模式；重复调用返回 ESP_OK
 */
esp_err_t netwifi_captive_start(esp_ip4_addr_t ap_ip, const char *portal_url);

/** 停止 DNS 任务（关闭 socket）。可在任意任务上下文调用 */
void netwifi_captive_stop(void);

/** 供 httpd 注册的探测处理器：一律 302 到配网页 */
esp_err_t netwifi_captive_probe_handler(httpd_req_t *req);

#ifdef __cplusplus
}
#endif
