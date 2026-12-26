/**
 * @file ui_actions.c
 * @brief 界面动作分派（对应 sim/win/main_win.c 的 on_action）
 *
 * 这是所有页面共用的"行为中枢"：
 *   页面只画 + 喊一句 ui_do_act(ACT_xxx, arg)，具体"跳哪页 / 改哪个状态 /
 *   重建哪一页"全在这里决定。
 *
 * 关键规则（都是用户明确要求过的，别改回去）：
 *   · 换端口**保持**曲线模式，不强制切回电压电流
 *   · 只有速率可用时才允许切到速率模式
 *   · 设置页改开关走"原地重建"（不淡入），淡入只留给真·跳转/返回
 *   · 危险操作（忘记网络/恢复出厂）要二次确认或长按
 */

#include "ui_actions.h"
#include "ui_shell.h"
#include "ui_pages.h"
#include "ui_state.h"
#include "ui_widgets.h"

#include "netwifi.h"
#include "wol.h"
#include "ota.h"
#include "weather_http.h"
#include "hostlink.h"
#include "bsp_board.h"
#include "bsp_hub.h"
#include "bsp_display.h"

#include "lvgl.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "act";

/* 设置页 6 个入口的 builder 表，顺序与 ui_page_settings.c 的 sub_idx_t 一致 */
static ui_page_builder_t sub_builder(int idx)
{
    switch (idx) {
    case 0: return ui_page_build_lang;
    case 1: return ui_page_build_wifi;
    case 2: return ui_page_build_weather;
    case 3: return ui_page_build_portstate;
    case 4: return ui_page_build_bright;
    case 5: return ui_page_build_about;
    default: return NULL;
    }
}

/** 波形页能否切到速率模式：上行链路建立才有速率数据 */
static bool wave_rate_available(void)
{
#if BSP_BOARD == BSP_BOARD_OSPTEK
    /* demo 板没有 CH637，hub.upstream_u2/u3 恒为 false。
     * 而波形页的「切换」按钮里有一道
     *     if (wave_mode == 0 && !wave_rate_available()) break;
     * 的闸门 —— 于是点切换**什么都不发生**，看起来像"按钮坏了"。
     * demo 板的速率曲线本来就是演示数据，放开这个限制。 */
    return true;
#else
    const bsp_state_t *st = bsp_board_state();
    return st->hub.upstream_u3 || st->hub.upstream_u2;
#endif
}

/* 1.5 秒后把"已清零"文字恢复 */
static void reset_done_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ui_state()->reset_done_port = -1;
    ui_shell_rebuild_page(UI_PG_WAVE);
}

/* 3 秒内没再点"忘记网络"就解除确认态 */
static void forget_disarm_cb(lv_timer_t *t)
{
    lv_timer_delete(t);
    ui_state()->forget_arm = 0;
    ui_shell_rebuild_sub();
}

/* 3 秒后把"再点一次确认"恢复 */
static void update_kick(void)
{
    /* ota_check_async() 内部已做防重入，重复调用安全 */
    ota_check_async();
}

void ui_do_act(int act, int arg)
{
    /* ⚠ 拖动翻页后的那一次"点击"必须丢弃。
     *
     * ui_shell 在松手时若位移超过阈值就会置 s_suppress_click，
     * 但**之前没人消费它** —— 结果是：用户滑到端口页松手，
     * 松手位置恰好落在某张端口卡片上，LVGL 仍派发 CLICKED，
     * 于是"滑动翻页"变成了"跳进波形页"，而且回不去（见下）。
     *
     * 放在这里统一拦，是因为所有页面最终都走 ui_do_act ——
     * 页面的按钮有的用 uiw_click（经 uiw_act），有的直接调 ui_do_act
     * （端口卡片、省份行、亮度格…），只在其中一处拦会漏。
     *
     * 注意：定时器回调（reset_done_cb / forget_disarm_cb）不经过这里，
     * 所以不会被误吞。 */
    if (ui_shell_suppress_click_consume()) {
        ESP_LOGW(TAG, "ACT %d(arg=%d) 被 suppress 吞掉（拖动翻页后的误触保护）", act, arg);
        return;
    }

    ui_state_t *st = ui_state();

    ESP_LOGI(TAG, "ACT %d arg=%d", act, arg);

    switch ((ui_act_t)act) {

    /* ---------------- 主页面切换 ---------------- */
    case ACT_PAGE:
        if (ui_shell_in_sub()) {
            /* 直接从子页跳主页面：先回到 root 再翻页 */
            ui_shell_back();
        }
        ui_shell_go_page((ui_page_t)arg);
        break;

    /* ---------------- 子页 ---------------- */
    case ACT_SUB: {
        ui_page_builder_t b = sub_builder(arg);
        if (b) ui_shell_open_sub_top(b);
        break;
    }

    case ACT_FAULT:
        ui_shell_open_sub_top(ui_page_build_fault);
        break;

    /* ---------------- 端口 / 波形 ---------------- */
    case ACT_WAVE_PORT:
        if (arg >= 0 && arg < BSP_MON_CH_NUM) st->sel_port = arg;
        /* **保持**当前曲线模式。原来这里强制切回电压电流，
         * 用户每换个口都得重新点一次"切换"，正在对比各口速率时尤其烦。 */
        ui_shell_rebuild_page(UI_PG_WAVE);
        ui_shell_go_page(UI_PG_WAVE);
        break;

    case ACT_WAVE_MODE:
        /* 电脑没连上 Hub 时没有速率数据，不允许切到速率模式 */
        if (st->wave_mode == 0 && !wave_rate_available()) break;
        st->wave_mode = (st->wave_mode == 0) ? 1 : 0;
        ui_shell_rebuild_page(UI_PG_WAVE);   /* 整张曲线换掉 */
        break;

    case ACT_RESET_CHARGE: {
        /* 按钮只出现在当前正在看的那个端口的波形页，所以目标口 = sel_port。
         * 旧写法把 arg 当端口，而 uiw_hold_btn 派发时 arg 恒为 0 ——
         * 实际总是"重置 1#"，屏上却显示当前口，用户会被骗。 */
        int pi = st->sel_port;
        if (pi >= 0 && pi < BSP_MON_CH_NUM) {
            bsp_board_reset_charge();
            st->reset_done_port = pi;
        }
        (void)arg;
        ui_shell_rebuild_page(UI_PG_WAVE);
        {
            lv_timer_t *t = lv_timer_create(reset_done_cb, 1500, NULL);
            lv_timer_set_repeat_count(t, 1);
        }
        break;
    }

    case ACT_RESET_DISARM:
        ui_shell_rebuild_page(UI_PG_WAVE);
        break;

    /* ---------------- 远程开机 ---------------- */
    case ACT_WOL_DONE:
        /* 同一个长按按钮：电脑在线时发送关机指令，电脑离线时发 WOL 魔术包。 */
        if (hostlink_is_online()) {
            if (st->remote_shutdown) {
                if (hostlink_send_cmd("shutdown", 3, NULL, 0) == ESP_OK) {
                    st->wake_state = 2;
                    ESP_LOGI(TAG, "已通过 HUB 请求上位机关机（3 秒后执行）");
                }
            }
        } else if (wol_has_target()) {
            uint8_t mac[WOL_MAC_LEN];
            if (wol_get_target(mac) == ESP_OK) {
                wol_send_async(mac);
                st->wake_state = 2;
            }
        }
        ui_shell_rebuild_page(UI_PG_WOL);
        break;

    /* ---------------- 语言 ---------------- */
    case ACT_LANG:
        /* English 按钮是 DISABLED 的，LVGL 不会派发 CLICKED；
         * 这里只接受"切回简体中文"，其他一律忽略。 */
        if (st->lang != 0) {
            st->lang = 0;
            ui_state_save();
        }
        ui_shell_rebuild_sub();
        break;

    /* ---------------- WiFi ---------------- */
    case ACT_WIFI_PROV:
        /* 用户主动打开：开热点 + 生成配对码。再次点击只是回到同一页。 */
        st->prov_on = 1;
        netwifi_start_provisioning();
        ui_shell_open_sub_top(ui_page_build_wifi_prov);
        break;

    case ACT_WIFI_FORGET:
        /* 危险操作二次确认：第一次点只把按钮换成"再点一次确认"，
         * 3 秒内没再点就恢复。确认后才真清除。 */
        if (!st->forget_arm) {
            st->forget_arm = 1;
            ui_shell_rebuild_sub();
            lv_timer_t *t = lv_timer_create(forget_disarm_cb, 3000, NULL);
            lv_timer_set_repeat_count(t, 1);
            break;
        }
        st->forget_arm = 0;
        netwifi_forget();
        ui_shell_rebuild_sub();
        ui_shell_rebuild_page(UI_PG_IDLE);
        ui_shell_rebuild_page(UI_PG_SETTINGS);
        break;

    case ACT_FORGET_DISARM:
        ui_shell_rebuild_sub();
        break;

    case ACT_WIFI_SCAN:
        /* 当前**不做设备屏扫描**：扫出来也没法在 560×170 上输密码，
         * 真正配网走手机网页（见 ui_pages_wifi.c 的说明）。
         * 这个动作留着给后续"扫描仅用于显示信号强度"的场景。 */
        break;

    /* ---------------- 固件更新 ---------------- */
    case ACT_OPEN_UPDATE:
        /* 从「关于」进入，返回时要回关于（一层返回目标） */
        ui_shell_open_sub(ui_page_build_update, ui_page_build_about);
        break;

    case ACT_UPDATE_ACTION:
        if (arg == 0) {                 /* 稍后：直接回上一页 */
            ui_shell_back();
        } else if (arg == 1) {          /* 立即更新 */
            ota_install_async();
            ui_shell_rebuild_sub();
        } else {                        /* 重新检查 */
            ota_check_async();
            /* HUB 的 WiFi 网络可能无法直连 GitHub；电脑在线时同时让
             * USBHub Desktop 取 hub manifest 并经 USB 回传（见 hostlink ota_manifest）。 */
            if (hostlink_is_online()) hostlink_send_cmd("ota_check_host", 0, NULL, 0);
            ui_shell_rebuild_sub();
        }
        break;

    /* ---------------- 天气 / 城市 ---------------- */
    case ACT_TOGGLE_IPAUTO:
        st->ip_auto = !st->ip_auto;
        ui_state_save();
        /* 立即让天气任务按新开关重算城市；否则要等 30 分钟定时器，
         * 用户看到的就是"开了自动定位，天气还是手动城市"。 */
        weather_request_refresh();
        ui_shell_rebuild_sub();
        ui_shell_rebuild_page(UI_PG_SETTINGS);
        ui_shell_rebuild_page(UI_PG_IDLE);
        break;

    case ACT_OPEN_CITY:
        /* 从「天气位置」进入：先按当前城市定位省份，列表聚焦已选城市。 */
        {
            extern void ui_city_open_sync(void);
            ui_city_open_sync();
        }
        /* 从「天气位置」进入，返回要回天气页 */
        ui_shell_open_sub(ui_page_build_city, ui_page_build_weather);
        break;

    case ACT_PICK_PROV:
        /* 切省份：只重建城市页，不离开。
         * 必须用"原地重建"（不淡入），否则用户往下翻省份时整页白闪一下。 */
        {
            extern void ui_city_set_prov(int idx);
            ui_city_set_prov(arg);
        }
        ui_shell_rebuild_sub();
        break;

    case ACT_PICK_CITY: {
        extern bool ui_city_pick(int idx);
        if (!ui_city_pick(arg)) break;
        /* 手选城市 = 明确切到手动模式；否则自动定位会把用户刚选的城市又盖掉。 */
        st->ip_auto = 0;
        ui_state_save();
        weather_request_refresh();
        /* **不自动返回**：用户可能还要接着挑别的城市。
         * 停在城市页，把新选的城市显示在顶部作为确认。 */
        ui_shell_rebuild_sub();
        ui_shell_rebuild_page(UI_PG_SETTINGS);
        ui_shell_rebuild_page(UI_PG_IDLE);
        break;
    }

    /* ---------------- 显示 ---------------- */
    case ACT_SET_BRIGHT:
        if (arg >= 0 && arg < 8 && arg != st->bright) {
            st->bright = arg;
            bsp_display_set_brightness((uint8_t)ui_state_bright_pct());
            ui_state_save();
        }
        ui_shell_rebuild_sub();
        ui_shell_rebuild_page(UI_PG_SETTINGS);
        break;

    case ACT_SET_OFFSCREEN:
        if (arg >= 0 && arg < 4 && arg != st->off_idx) {
            st->off_idx = arg;
            ui_state_save();
        }
        ui_shell_rebuild_sub();
        break;

    case ACT_MUSIC_PREV: hostlink_send_cmd("media_prev", 0, NULL, 0); break;
    case ACT_MUSIC_PLAY: hostlink_send_cmd("media_play", 0, NULL, 0); break;
    case ACT_MUSIC_NEXT: hostlink_send_cmd("media_next", 0, NULL, 0); break;
    case ACT_VOL_DOWN:   hostlink_send_cmd("volume_down", 0, NULL, 0); break;
    case ACT_VOL_UP:     hostlink_send_cmd("volume_up", 0, NULL, 0); break;
    case ACT_OTA_EXIT:
        /* 本次 OTA 模式标志在启动时已清除；重启即回到正常 HID-only 固件。 */
        bsp_hub_quiesce();
        esp_restart();
        break;
    case ACT_OVC_RESET:
        bsp_board_reset_ovc();
        ui_shell_rebuild_sub();
        break;

    /* ---------------- 恢复出厂 ---------------- */
    case ACT_FACTORY_RESET:
        /* 真机语义：擦除 netwifi / wol / uicfg 三个命名空间后重启。
         * 注意 **不能** 直接 nvs_flash_erase() —— 那会连 WiFi 校准数据一起清掉。 */
        ESP_LOGW(TAG, "恢复出厂设置：擦除配置并重启");
        netwifi_forget();
        {
            nvs_handle_t h;
            if (nvs_open("uicfg", NVS_READWRITE, &h) == ESP_OK) {
                nvs_erase_all(h);
                nvs_commit(h);
                nvs_close(h);
            }
        }
        bsp_hub_quiesce();
        esp_restart();
        break;

    default:
        ESP_LOGW(TAG, "未处理的动作 %d（arg=%d）", act, arg);
        break;
    }
}
