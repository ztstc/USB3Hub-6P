/**
 * @file ui_pages_wifi.c
 * @brief WiFi 相关子页：主页 / 手机配网说明
 *
 * 版式照搬 sim/main.c 的 build_wifi_page() 与 build_wifi_prov()。
 *
 * 重要设计（用户明确要求的）：
 *   "SSID 选择 + 密码输入都统一到手机" —— 设备屏 560×170 放不下键盘，
 *   也不该在屏上输密码。所以设备屏**只做状态展示 + 入口引导**，
 *   真正的配网在 netwifi 的 HTTP 配网页里完成。
 *   这也是为什么没有"设备屏扫描列表"：扫描了也没法在屏上输密码，纯摆设。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "netwifi.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_netif.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_wifi";

/**
 * 配网页销毁时关热点。
 *
 * 为什么在这里而不是在按钮回调里：
 *   用户可能用"←"返回，也可能直接滑页离开 —— 所有路径都会销毁页面对象，
 *   挂在 LV_EVENT_DELETE 上才能覆盖全部情况。
 *   热点必须离开就关：它开着会持续占用 WiFi 射频，还让用户以为设备在等人连。
 */
static void prov_page_free_cb(lv_event_t *e)
{
    LV_UNUSED(e);
    if (netwifi_prov_active()) {
        netwifi_stop_provisioning();
        ESP_LOGI(TAG, "离开配网页，热点已关闭");
    }
}

/** 取本机 IP（未连接返回 "—"） */
static bool sta_ip(char *out, size_t cap)
{
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!n) return false;
    esp_netif_ip_info_t ip;
    if (esp_netif_get_ip_info(n, &ip) != ESP_OK) return false;
    if (ip.ip.addr == 0) return false;

    snprintf(out, cap, "%d.%d.%d.%d",
             (int)(ip.ip.addr & 0xFF), (int)((ip.ip.addr >> 8) & 0xFF),
             (int)((ip.ip.addr >> 16) & 0xFF), (int)((ip.ip.addr >> 24) & 0xFF));
    return true;
}

/* ============================================================
 * WiFi 主页
 * ============================================================ */
lv_obj_t *ui_page_build_wifi(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    ui_state_t *st = ui_state();
    bool conn = netwifi_is_ready();
    const char *ssid = netwifi_get_ssid();

    const char *hdr_right = st->forget_arm ? "再次点击确认"
                          : (conn ? "已连接" : (ssid && ssid[0] ? "未连接" : "未设置"));
    uiw_chrome(s, "WiFi", hdr_right, st->forget_arm ? 0xF0C572 : C_T3);

    /* ---- 当前网络 ---- */
    uiw_text(s, "当前网络", 20, 46, &font_12, C_T2);
    if (conn) {
        uiw_wifi(s, 404, 44, netwifi_level(), C_GREEN, 0x3C424B, 12);
        uiw_text_r(s, (ssid && ssid[0]) ? ssid : "已连接", 20, 44, &fontb_14, C_T1);
    } else {
        uiw_wifi_off(s, 400, 44, 12);
        uiw_text_r(s, (ssid && ssid[0]) ? "未连接" : "未设置", 20, 44, &fontb_14, 0xF0C572);
    }
    uiw_hline(s, 20, 66, 520, 0x1E2228);

    /* ---- 地址与状态 ---- */
    char ipb[24] = "—";
    if (conn) sta_ip(ipb, sizeof(ipb));
    uiw_row2(s, 68, "地址", ipb, C_T1, 1, &fontb_12);

    /* 状态文案：不写 dBm（那是硬件术语，用户看不懂）。
     * 用"信号好/一般/较弱"这种能对应到实际感受的说法。 */
    const char *stat_txt;
    uint32_t stat_col;
    if (!conn) {
        stat_txt = (ssid && ssid[0]) ? "连不上 · 检查密码" : "还没设置网络";
        stat_col = 0xF0C572;
    } else {
        stat_txt = "已连接 · 信号好";
        stat_col = 0x7FE0B0;
    }
    uiw_row2(s, 90, "状态", stat_txt, stat_col, 0, &fontb_12);

    /* ---- 两个 44px 按钮 ----
     * 原来 28px 高：在 560×170 的屏上点"忘记网络"十次有三次点空。
     * 走 ACT 的动作号直接交给 uiw_pill_btn；只有带参数的才需要 _ud 变体。 */
    lv_obj_t *b1 = uiw_pill_btn(s, 14, 112, 320, 44,
                                st->prov_on ? "配对中 · 点此查看配对码"
                                            : "打开热点，用手机设置",
                                0x1B2733, 0x33566F, 0x9CCBF0, ACT_WIFI_PROV);

    /* 忘记网络：危险操作用红色，并且需要二次确认（顶部状态栏提示） */
    lv_obj_t *b2 = uiw_pill_btn(s, 346, 112, 200, 44,
                                st->forget_arm ? "再点一次，确认忘记" : "忘记网络",
                                st->forget_arm ? 0x1A1E19 : 0x241413,
                                C_RED_B, 0xFFB4A6, ACT_WIFI_FORGET);

    (void)b1; (void)b2;
    return s;
}

/* ============================================================
 * 手机配网说明页
 *
 * 真机这里要显示：热点名（netwifi_get_ap_ssid）、配对码（netwifi_get_pair_code）、
 * 以及"用手机连这个热点，会自动弹出网页"的指引。
 * 配对码是为防止陌生人在公共场合抢连热点。
 * ============================================================ */
lv_obj_t *ui_page_build_wifi_prov(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    uiw_chrome(s, "手机设置网络", NULL, 0);

    uiw_text(s, "1. 手机连热点", 20, 46, &font_12, C_T2);
    uiw_text(s, netwifi_get_ap_ssid(), 140, 42, &fontb_14, C_T1);

    uiw_text(s, "2. 自动弹出网页", 20, 74, &font_12, C_T2);
    uiw_text(s, "没弹出就打开 192.168.4.1", 140, 74, &font_12, C_T3);

    uiw_text(s, "3. 配对码", 20, 102, &font_12, C_T2);
    {
        const char *code = netwifi_get_pair_code();
        if (code && code[0]) {
            /* 配对码 4 位数字，用大号粗体，方便对屏输入 */
            uiw_text(s, code, 140, 92, &fontb_24, 0x9CCBF0);
        } else {
            uiw_text(s, "未开启热点", 140, 102, &font_12, C_T3);
        }
    }

    uiw_hline(s, 14, 122, 532, 0x1A1E25);
    uiw_text(s, "配好后热点会自动关闭，设备会重新连上原来的网络", 14, 128, &font_12, C_T3);

    /* 离开本页要关热点 —— 由 shell 的 ui_shell_back 无法感知，
     * 所以在页面销毁回调里关。 */
    lv_obj_add_event_cb(s, prov_page_free_cb, LV_EVENT_DELETE, NULL);
    return s;
}
