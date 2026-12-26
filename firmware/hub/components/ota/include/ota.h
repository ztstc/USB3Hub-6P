#pragma once
/**
 * @file ota.h
 * @brief 固件 OTA：清单检查 + HTTPS 下载 + 双分区回滚
 *
 * 用户看到的三条路径：
 *   ① 自动：开机 5 分钟后检查一次，之后每 24h 一次（可关）
 *   ② 手动：设置 → 关于 → 检查更新
 *   ③ 兜底：长按组合键进下载模式，用 esptool 线刷（本模块不参与）
 *
 * 回滚：新固件启动后必须先调 ota_mark_valid()；若在 CONFIG_BOOTLOADER_APP_ROLLBACK
 *       的时间窗内没有确认，下次上电会自动退回上一版。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OTA_ST_IDLE = 0,      /* 还没检查过 */
    OTA_ST_CHECKING,      /* 正在拉 manifest */
    OTA_ST_UP_TO_DATE,    /* 已是最新 */
    OTA_ST_AVAILABLE,     /* 有新版，等用户点"立即更新" */
    OTA_ST_DOWNLOADING,   /* 下载中，看 progress */
    OTA_ST_REBOOT,        /* 写完并校验通过，即将重启 */
    OTA_ST_FAILED,        /* 失败，看 err */
} ota_state_t;

typedef struct {
    ota_state_t state;
    int         progress;       /* DOWNLOADING 时有效：0~100；-1 = 总量未知（chunked） */
    char        cur_ver[32];
    char        new_ver[32];
    char        notes[80];      /* 新版说明，来自 manifest */
    char        err[48];
} ota_info_t;

/** 初始化（读当前版本、注册回滚确认），不联网 */
esp_err_t ota_init(void);

/** 触发一次检查（非阻塞，内部起任务） */
void ota_check_async(void);

/** 触发下载安装（非阻塞；state 必须是 AVAILABLE） */
void ota_install_async(void);

/** 读当前状态（UI 每 200ms 轮询，不要持有指针跨任务用） */
const ota_info_t *ota_get_info(void);

/**
 * @brief 新固件启动成功后调用，取消自动回滚
 *
 * 调用时机：UI 起来 + 关键自检（屏亮、I2C 有应答）通过之后，不要一开机就调，
 * 否则等于关掉了回滚保护。
 */
void ota_mark_valid(void);

/** 当前运行的 OTA 镜像是否处于“等待启动自检确认”状态。 */
bool ota_pending_verify(void);

/** 上位机通过 USB 转发的 manifest（HUB 无法直连 GitHub 时的回退）。 */
void ota_accept_host_manifest(const char *line);

#ifdef __cplusplus
}
#endif
