#pragma once
/**
 * @file timesync.h
 * @brief 系统时间基准：SNTP 校时 + 编译期兜底
 *
 * 为什么必须有这一层：
 *   GUI 上的时钟、天气、以及 **OTA 的 HTTPS 证书校验**全都读系统时间。
 *   没有校时的时候系统时间从 1970 起，`esp-tls` 一看证书「还没生效」
 *   就直接握手失败——表现为「点立即更新必然失败」，而且报错信息（证书
 *   时间）跟真实原因（没校时）看起来毫无关系，是最典型的坑。
 *
 * 三层时间来源，优先级从高到低：
 *   1) SNTP（**4 个服务器依次回退**，联网后自动同步，之后周期性重同步）
 *      顺序：ntp.aliyun.com → ntp.tencent.com → cn.pool.ntp.org → time.apple.com
 *      回退由 lwIP 的 sntp_try_next_server() 原生完成：主服务器超时、
 *      收到 Kiss-of-Death、或报文解析失败时自动换下一个。
 *      可用 Kconfig 的 TIMESYNC_NTP_SERVER2/3/4 留空来减档。
 *   2) 固件编译时间（`__DATE__` / `__TIME__`）——没网也能让时钟「看起来是今天」，
 *      证书校验通常也能过；缺点是刷了新固件时间才会更新
 *   3) 1970（都没有时）——此时 timesync_valid() 返回 false，UI 应显示「--:--」，
 *      OTA 应直接拒绝并提示「请先联网校时」，而不是让 TLS 去报一堆证书错误
 *
 * 时区固定 UTC+8（中国）。跨时区不是本品需求，不做运行时切换。
 */

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"

/** 启动时间服务（非阻塞）：设时区、打编译期兜底、起同步任务。可重复调用。 */
esp_err_t timesync_start(void);

/**
 * 时间是否可信（> 2025-01-01）。
 *
 * 注意：编译期兜底也算可信——它足以让证书校验通过。真正返回 false 的只有
 * 「从没校过时」这一种情况。
 */
bool timesync_valid(void);

/** 取本地时间（已按 UTC+8 换算）。未就绪时返回 ESP_ERR_INVALID_STATE。 */
esp_err_t timesync_now(struct tm *out);

/** 已成功 SNTP 同步过至少一次（区别于只有编译期兜底） */
bool timesync_synced(void);

/** 供日志/UI 显示，例如 "2026-12-02 11:35（SNTP）" / "2026-12-02 11:35（编译期）" */
const char *timesync_source_str(void);
