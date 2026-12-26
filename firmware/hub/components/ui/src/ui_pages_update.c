/**
 * @file ui_pages_update.c
 * @brief 固件更新子页（4 种状态）
 *
 * 状态来自 ota_get_info()，不是画死的文字：
 *   IDLE / CHECKING → "正在检查"
 *   UP_TO_DATE      → "已是最新版本"
 *   AVAILABLE       → 显示新版本号 + 说明 + 「立即更新 / 稍后」
 *   DOWNLOADING     → 进度条（progress = -1 表示总量未知）
 *   REBOOT          → "即将重启"
 *   FAILED          → 错误原因 + 「重试」
 *
 * 从「关于」进入时，返回要回关于页 —— 这由 ui_actions.c 的
 * ui_shell_open_sub(builder, ui_page_build_about) 处理。
 */

#include "ui_pages.h"
#include "ui_widgets.h"
#include "ui_state.h"
#include "ui_actions.h"

#include "ota.h"

#include "lvgl.h"
#include "esp_log.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "pg_update";

/* 更新页三个按钮的专用回调。
 *
 * ⚠ 这里**不能**再把动作写成 `ACT_UPDATE_ACTION + n` 传给 uiw_click：
 *   那个接口只接一个 int，而 ACT_UPDATE_ACTION 的枚举值是 12，
 *   +1 = 13 正好是 ACT_OPEN_UPDATE、+2 = 14 是 ACT_TOGGLE_IPAUTO，
 *   于是"立即更新"会打开更新页、"重新检查"会去切天气自动定位。
 *   改成动作号与参数分开传，编译期也更容易看出问题。 */
static void upd_back_cb(lv_event_t *e)    { (void)e; ui_do_act(ACT_UPDATE_ACTION, 0); }
static void upd_install_cb(lv_event_t *e) { (void)e; ui_do_act(ACT_UPDATE_ACTION, 1); }
static void upd_recheck_cb(lv_event_t *e) { (void)e; ui_do_act(ACT_UPDATE_ACTION, 2); }

lv_obj_t *ui_page_build_update(void)
{
    lv_obj_t *s = uiw_screen(NULL);
    const ota_info_t *oi = ota_get_info();
    ota_state_t stt = oi ? oi->state : OTA_ST_IDLE;

    const char *title;
    switch (stt) {
    case OTA_ST_CHECKING:    title = "正在检查";   break;
    case OTA_ST_UP_TO_DATE:  title = "已是最新";   break;
    case OTA_ST_AVAILABLE:   title = "有新版本";   break;
    case OTA_ST_DOWNLOADING: title = "正在更新";   break;
    case OTA_ST_REBOOT:      title = "即将重启";   break;
    case OTA_ST_FAILED:      title = "更新失败";   break;
    default:                 title = "未检查";     break;
    }
    uiw_chrome(s, "系统更新", title, C_T3);

    char cur[48];
    const esp_app_desc_t *d = esp_app_get_description();
    snprintf(cur, sizeof(cur), "当前 v%s", d ? d->version : "?");

    switch (stt) {
    case OTA_ST_CHECKING:
        uiw_text(s, cur, 20, 44, &font_12, C_T2);
        uiw_text(s, "正在检查更新…", 20, 76, &font_14, C_T1);
        break;

    case OTA_ST_UP_TO_DATE:
        uiw_text(s, cur, 20, 44, &font_12, C_T2);
        uiw_text(s, "已经是最新版本", 20, 76, &font_14, 0x7FE0B0);
        uiw_text(s, "有新版本时会在这里提示", 20, 102, &font_12, C_T3);
        /* 已是最新也允许不重启设备直接重新检查。 */
        uiw_pill_btn_ud(s, 196, 112, 174, 44, "重新检查", 0x17222E, 0x33566F, 0x9CCBF0,
                        upd_recheck_cb, NULL);
        uiw_pill_btn_ud(s, 386, 112, 160, 44, "返回", 0x16181D, 0x2C3037, C_T2,
                        upd_back_cb, NULL);
        break;

    case OTA_ST_AVAILABLE:
        uiw_text(s, cur, 20, 42, &font_12, C_T2);
        {
            char nv[48];
            snprintf(nv, sizeof(nv), "新版本 v%s", oi->new_ver[0] ? oi->new_ver : "?");
            uiw_text(s, nv, 20, 62, &fontb_14, 0x7FE0B0);
        }
        if (oi->notes[0]) {
            /* 说明文字可能较长，给两行空间 */
            lv_obj_t *nt = uiw_text(s, oi->notes, 20, 84, &font_12, C_T3);
            lv_obj_set_width(nt, 340);
            lv_label_set_long_mode(nt, LV_LABEL_LONG_WRAP);
        }
        uiw_pill_btn_ud(s, 168, 112, 230, 44, "立即更新", 0x17222E, 0x33566F, 0x9CCBF0,
                        upd_install_cb, NULL);
        uiw_pill_btn_ud(s, 406, 112, 140, 44, "稍后", 0x16181D, 0x2C3037, C_T2,
                        upd_back_cb, NULL);
        break;

    case OTA_ST_DOWNLOADING: {
        uiw_text(s, cur, 20, 44, &font_12, C_T2);

        char pb[32];
        if (oi->progress >= 0) snprintf(pb, sizeof(pb), "%d%%", oi->progress);
        else                   snprintf(pb, sizeof(pb), "下载中…");
        uiw_text(s, pb, 20, 70, &fontb_20, C_T1);

        /* 进度条：progress == -1（chunked 无总量）时不画比例，只画一条流动的条 */
        uiw_box(s, 20, 100, 520, 6, 0x20242B, 3);
        if (oi->progress >= 0) {
            int w = 520 * oi->progress / 100;
            if (w > 520) w = 520;
            uiw_box(s, 20, 100, w, 6, C_GREEN, 3);
        } else {
            /* 未知总量：给一条半宽的静条，明确"在动但不知道还剩多少" */
            uiw_box(s, 20, 100, 260, 6, C_GREEN, 3);
        }

        uiw_text(s, "更新过程中请不要断电", 20, 118, &font_12, C_T3);
        uiw_text(s, "完成后设备会自动重启", 20, 138, &font_12, C_T3);
        break;
    }

    case OTA_ST_REBOOT:
        uiw_text(s, cur, 20, 44, &font_12, C_T2);
        uiw_text(s, "更新完成，即将重启", 20, 76, &font_14, 0x7FE0B0);
        break;

    case OTA_ST_FAILED:
        uiw_text(s, cur, 20, 44, &font_12, C_T2);
        uiw_text(s, "更新没能完成", 20, 70, &font_14, 0xF0A093);
        if (oi->err[0]) {
            lv_obj_t *eb = uiw_text(s, oi->err, 20, 94, &font_12, C_T3);
            lv_obj_set_width(eb, 340);
            lv_label_set_long_mode(eb, LV_LABEL_LONG_WRAP);
        }
        uiw_pill_btn_ud(s, 386, 112, 160, 44, "重试", 0x17222E, 0x33566F, 0x9CCBF0,
                     upd_recheck_cb, NULL);
        break;

    default:
        uiw_text(s, cur, 20, 44, &font_12, C_T2);
        uiw_text(s, "还没检查过", 20, 76, &font_14, C_T1);
        uiw_pill_btn_ud(s, 386, 112, 160, 44, "检查", 0x17222E, 0x33566F, 0x9CCBF0,
                     upd_recheck_cb, NULL);
        break;
    }

    return s;
}
