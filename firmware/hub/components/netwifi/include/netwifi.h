#pragma once
/**
 * @file netwifi.h
 * @brief WiFi STA 联网 + SoftAP 配网
 *
 * 两层职责：
 *  1) 给 OTA 提供"能不能上网"的唯一判据：netwifi_is_ready()
 *  2) 给 GUI 的 WiFi 子页提供真实操作：
 *       「扫描网络」 -> netwifi_scan()          返回 SSID / RSSI / 是否加密
 *       「手机配网」 -> netwifi_start_provisioning()
 *                       手机连 USBHub-XXXX（MAC 派生）后打开 192.168.4.1，
 *                       网页里选 SSID + 输密码，POST /connect
 *                       内部调用 netwifi_apply_config()
 *       「连接」     -> netwifi_apply_config()   写 NVS + 立即重连
 *       「忘记网络」 -> netwifi_forget()          清 NVS + 断开
 *
 * 凭据优先级：NVS("netwifi" 命名空间) > menuconfig 的 NETWIFI_SSID/PASSWORD。
 * 两者都没有时仍然初始化 WiFi 驱动，但不发起连接 —— 这样配网页依然可用，
 * 也不会像旧版那样反复重试占位 SSID 把日志刷满。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NETWIFI_SSID_MAX 33
#define NETWIFI_PASS_MAX 65
#define NETWIFI_SCAN_MAX 12

/** 一条扫描结果，与 GUI「选择网络」页的一行一一对应 */
typedef struct {
    char  ssid[NETWIFI_SSID_MAX];
    int8_t rssi;
    bool   secured;      /* true = WPA/WPA2/企业，false = 开放网络 */
} netwifi_ap_t;

/** 初始化 NVS + netif + WiFi（非阻塞）。无论有没有凭据都应调用。 */
esp_err_t netwifi_init(void);

/** 已关联且拿到 IPv4 —— OTA 可以联网 */
bool netwifi_is_ready(void);

/** 阻塞等待联网，最多 timeout_ms；返回是否已就绪 */
bool netwifi_wait_ready(uint32_t timeout_ms);

/** 当前连接信号格数：0=未连接, 1~4=格数。UI 的 WiFi 图标统一用它，
 *  避免"状态栏 3 格、设置页写死 4 格"这种自相矛盾。 */
int netwifi_level(void);

/** 扫描周边 AP，按 RSSI 从强到弱排序；返回条数，负数表示失败 */
int netwifi_scan(netwifi_ap_t *out, int max, uint32_t timeout_ms);

/** 保存凭据到 NVS 并立即切换 STA 重连。供配网页 POST /connect 与 GUI「连接」调用 */
esp_err_t netwifi_apply_config(const char *ssid, const char *password);

/** 清除 NVS 凭据并断开（GUI「忘记网络」） */
esp_err_t netwifi_forget(void);

/** 当前生效的 SSID；未配置时返回空串 */
const char *netwifi_get_ssid(void);

/**
 * 当前是否已保存非空密码（开放网络返回 false）。
 *
 * 供上位机 hello_ack 的 cfg.has_pass 字段使用——只报有无，**永不回传明文**。
 */
bool netwifi_has_password(void);

/**
 * 配网 SoftAP 的完整 SSID，例如 "USBHub-3F2A"。
 *
 * 由 CONFIG_NETWIFI_AP_SSID 前缀 + WiFi STA MAC 后 2 字节（%02X%02X）派生，
 * 在 netwifi_init() 时生成一次，之后只读，跨任务调用安全。
 * GUI 的「手机配网」页、状态行、以及手机配网页里显示的热点名都必须用
 * 这个返回值，不要在 UI 里硬编码，否则屏上名字与真实 SSID 会不一致。
 */
const char *netwifi_get_ap_ssid(void);

/** 供 GUI「状态」行显示，例如 "已连接 · -58 dBm" / "配网中 · USBHub-3F2A" */
const char *netwifi_state_str(void);

/**
 * 启动 SoftAP + HTTP 配网页（192.168.4.1）；重复调用返回 ESP_OK。
 *
 * 只有用户在「设置 → WiFi」里主动打开时才调用；**不要在开机或忘记网络后自动调用**。
 * 每次调用都会生成新的 4 位配对码（见 netwifi_get_pair_code）。
 */
esp_err_t netwifi_start_provisioning(void);

/** 停止 HTTP server + DNS 劫持，并切回纯 STA 模式；配对码同时作废 */
void netwifi_stop_provisioning(void);

/** 配网热点是否正在运行（用户正停在配网页时为 true） */
bool netwifi_prov_active(void);

/** 配对码状态，供屏上显示「手机输错了」「已换新码」等提示 */
typedef enum {
    NETWIFI_PAIR_OK = 0,      /* 正常，尚无提交 */
    NETWIFI_PAIR_WRONG,       /* 手机提交的配对码不对 */
    NETWIFI_PAIR_ROTATED,     /* 配对码已更换，屏上要提示重新输入 */
    NETWIFI_PAIR_LOCKED,      /* 连错太多次，60 秒内拒绝提交 */
} netwifi_pair_status_t;

/**
 * 当前 4 位配对码，例如 "0347"；**配网没开时返回空串 ""**。
 *
 * 热点保持开放（只有开放网络才会触发手机自动弹出配网页），由这个码保护「提交」：
 * 配网页必须填对它才会写入 WiFi 与开机 MAC。码不写入 NVS，只在本次配网期间有效；
 * 5 分钟无人连接或连续输错 5 次会自动更换。GUI 应在配网页用大字显示它。
 */
const char *netwifi_get_pair_code(void);

/** 最近一次配对码校验的结果；UI 据此显示提示，显示完可调 netwifi_pair_ack() 清除 */
netwifi_pair_status_t netwifi_pair_status(void);

/** UI 已显示过当前状态，清除一次性提示（WRONG / ROTATED） */
void netwifi_pair_ack(void);

#ifdef __cplusplus
}
#endif
