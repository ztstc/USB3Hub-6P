#pragma once
/**
 * @file weather_cfg.h
 * @brief apihz.cn 凭据的持久化（NVS）与脱敏展示
 *
 * 为什么单独拆一层：凭据要跨多处使用（天气请求、IP 定位请求、配网页、
 * 屏上状态行、上位机上报），但**写入路径只有一个**（手机配网页 POST /weather）。
 * 集中在这一层，才能保证"写入时校验、读取时脱敏"这两条规则不被绕过。
 *
 * 两条硬规则：
 *   ① **脱敏**：屏上和上位机上报只允许出现 wcfg_id_masked() / wcfg_key_masked()，
 *      绝不允许把 key 原文送上屏 —— 屏幕在公共场合会暴露凭据。
 *   ② **格式校验**：id 必须是 8 位十进制数字，key 必须是 20~32 位纯 ASCII 字母数字。
 *      不合法的值一律拒绝写入，不存进 NVS（否则请求必然 400，用户还以为是网络问题）。
 */

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#define WCFG_ID_MAX   16    /* 8 位数字 + 余量 */
#define WCFG_KEY_MAX  40    /* 实测 apihz key 约 21 字符，留余量 */

/** 校验结果：配网页据此决定要不要落盘 */
typedef enum {
    WCFG_OK = 0,
    WCFG_ERR_ID_FORMAT,    /* id 不是 8 位数字 */
    WCFG_ERR_KEY_FORMAT,   /* key 含非法字符或长度不对 */
    WCFG_ERR_ID_EMPTY,     /* 允许清空，但同时必须清 key */
    WCFG_ERR_KEY_EMPTY,
} wcfg_result_t;

/** 初始化：读 NVS 到内存缓存。NVS 不可用时返回错误但不崩，功能降级为"未配置"。 */
esp_err_t wcfg_init(void);

/** 是否已配置（id 与 key 都非空） */
bool wcfg_configured(void);

/** 取 id / key 原文（**仅供底层 HTTP 请求使用，不要直接上屏**） */
const char *wcfg_id(void);
const char *wcfg_key(void);

/**
 * 脱敏串，例如 "1000…" / "15h…"。
 * 未配置时返回 "(未配置)"。返回内部静态缓冲，跨任务调用安全（只读）。
 */
const char *wcfg_id_masked(void);
const char *wcfg_key_masked(void);

/**
 * 写入并落盘。**会先校验格式**，不合法直接返回错误、不写 NVS。
 * id 与 key 全为空串时表示"清除配置"，这是合法操作。
 */
wcfg_result_t wcfg_set(const char *id, const char *key);

/** 清除配置（擦 NVS 里这两个 key） */
esp_err_t wcfg_clear(void);

/** 把 wcfg_result_t 翻成给用户看的中文（配网页与屏上共用同一套文案） */
const char *wcfg_result_str(wcfg_result_t r);
