#pragma once
/**
 * @file weather_http.h
 * @brief 天气/定位的 HTTP 拉取层（apihz.cn）
 *
 * 补齐 weather 组件缺的最后一环：
 *   weather_conv.c 已负责 JSON → 结构体（并有单测），
 *   但没有任何代码真正发请求。本文件就做这件事。
 *
 * 接口（与 weather_conv.c 文件头记录的实测样例同源）：
 *   天气  GET https://cn.apihz.cn/api/tianqi/tqyb.php?id&key&sheng&place
 *   定位  GET https://cn.apihz.cn/api/ip/chaapi.php?id&key&td
 *
 * 频率限制：apihz 免费额度有限（按次计费），所以：
 *   · 天气不早于 30 分钟拉一次
 *   · 定位只在"自动定位"开启且当前无城市时拉一次
 * 两者都失败时**保留上一次的值**，不清空 —— 断网时屏上还显示旧天气，
 * 比显示空白天更合理（和"传感器读不到 ≠ 电流为零"同一个原则）。
 */

#include "weather_conv.h"
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/**
 * @brief 注入"取当前手动选择的城市"的回调。
 *
 * 为什么用回调而不是直接读 ui 的全局：
 *   weather 是底层组件，ui 是上层。让 weather 依赖 ui 会形成
 *   循环依赖（ui 已经 REQUIRES weather 来做凭据页）。
 *   回调注入保持了 weather 的独立性，也方便单测替身。
 *
 * @param cb 返回城市名（如"广州"），可为 NULL 表示不提供手动城市
 */
void weather_set_city_provider(const char *(*cb)(void));

/**
 * @brief 注入"自动定位是否开启"的回调。
 *
 * 为什么需要：天气任务必须知道当前是自动还是手动。
 * 原来它只要 s_loc_ok=true 就优先用定位城市 —— 即使用户已经关掉自动定位，
 * 或者手动选了别的城市，屏上仍会显示定位城市的天气。
 */
typedef bool (*weather_auto_provider_t)(void);
void weather_set_auto_provider(weather_auto_provider_t cb);

/**
 * @brief 启动天气服务：内部起一个低频任务，按需拉取。
 *
 * 无网络时不会阻塞启动，任务自己等 WiFi。
 */
esp_err_t weather_http_start(void);

/**
 * @brief 取当前天气快照（只读，线程安全拷贝）。
 *
 * @return true = 有可用数据（哪怕是很久以前拉的）；false = 从来没成功过
 */
bool weather_get(weather_data_t *out);

/** 最近一次成功的拉取距今多少秒（从未成功返回 -1） */
int  weather_age_sec(void);

/** 立即请求刷新（不等定时器）。同一时刻只会有一次请求在飞。 */
void weather_request_refresh(void);

/** 当前定位结果（自动定位开启且成功过才有内容） */
bool weather_get_location(ip_loc_t *out);
