#pragma once
/**
 * @file weather_conv.h
 * @brief 接口盒子（apihz.cn）返回 JSON → 结构体，纯函数、可单测
 *
 * 为什么单独拆一层：JSON 解析是最容易在边界上出错的地方 ——
 * 字段缺失、类型不对（温度是字符串 "29.7" 还是数字 29.7）、code != 200、
 * 中文乱码。把它做成不依赖网络/不依赖 NVS 的纯函数，才能像
 * host/test_ina3221_conv.c 那样用 gcc 在 PC 上跑一遍边界用例。
 *
 * 复用 hostlink 的 json_lite（它已支持一层嵌套，正好够 nowinfo.temperature）。
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 天气结果 */
typedef struct {
    float  temp_c;         /* 当前温度；NAN 表示缺 */
    int    humidity;       /* 相对湿度 %；-1 表示缺 */
    /* "晴转多云" 最坏情况：两个 16 字节串 + "转" + 结束符 = 34 字节。
     * 原来给 24 会触发 -Werror=format-truncation（真会截断）。 */
    char   weather[40];    /* 白天/夜间天气，如 "多云" 或 "晴转多云" */
    char   sheng[16];      /* 省 */
    char   shi[24];        /* 市 / 区名 */
    char   uptime[24];     /* 数据更新时间（原始串，仅供展示） */
} weather_data_t;

/** IP 定位结果 */
typedef struct {
    char sheng[16];
    char shi[24];
    char isp[24];
} ip_loc_t;

/**
 * 解析天气接口返回。
 *
 * @return true = code 200 且至少拿到温度；false = 失败（调用方保留上一次的值）
 *
 * 关键点：apihz 用 `code` 而非 HTTP 状态码表示业务结果。HTTP 200 但 code=400
 * 也是失败（秘钥错、地名查不到），必须查 code，不能只看 HTTP。
 */
bool weather_parse(const char *json, weather_data_t *out);

/** 解析 IP 定位返回。code != 200 或省市都缺时返回 false */
bool ip_loc_parse(const char *json, ip_loc_t *out);

/**
 * 从 "code":xxx 里取状态码，取不到返回 -1。
 * 两个接口共用，单测里能单独验证。
 */
int  weather_json_code(const char *json);

#ifdef __cplusplus
}
#endif
