/**
 * @file weather_conv.c
 * @brief JSON → 结构体（纯函数，无网络、无 NVS、无 FreeRTOS）
 *
 * 数据来源：接口盒子 apihz.cn（中国气象局数据）
 *   天气  GET https://cn.apihz.cn/api/tianqi/tqyb.php?id&key&sheng&place
 *   定位  GET https://cn.apihz.cn/api/ip/chaapi.php?id&key&td
 *
 * 实测返回样例（节选）：
 *   {"code":200,"sheng":"广东","shi":"广州","name":"广州",
 *    "weather1":"多云","weather2":"晴","wd1":"30","wd2":"23",
 *    "nowinfo":{"temperature":29.7,"humidity":72,"pressure":1008,
 *               "feelst":32.5,"uptime":"2025/09/24 13:35"}}
 *
 * 注意 apihz 的一个坑：**温度在不同接口里类型不一致** ——
 * 有的返回数字 29.7，有的返回字符串 "30"（如 wd1/wd2）。
 * 所以取值时数字和字符串两种都要试。
 */

#include "weather_conv.h"
#include "json_lite.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>   /* atof */
#include <string.h>

int weather_json_code(const char *json)
{
    if (!json) return -1;
    int code = -1;
    if (!json_get_int(json, "code", &code)) return -1;
    return code;
}

/* 取数值，先按数字试，失败再按字符串试（见文件头"类型不一致"的坑） */
static bool get_num_lenient(const char *json, const char *path, double *out)
{
    if (json_get_num(json, path, out)) return true;

    char tmp[24];
    if (json_get_str(json, path, tmp, sizeof(tmp))) {
        /* 字符串里可能带单位或空白，只取前导数字部分 */
        char *p = tmp;
        while (*p == ' ') p++;
        double v = atof(p);
        if (v != 0.0 || *p == '0') { *out = v; return true; }
    }
    return false;
}

/* 按若干候选路径依次尝试取字符串，第一个成功的就用它 */
static void get_str_any(const char *json, const char *pa, const char *pb,
                        char *out, size_t cap)
{
    out[0] = '\0';
    if (pa && json_get_str(json, pa, out, cap) && out[0]) return;
    if (pb) json_get_str(json, pb, out, cap);
}

bool weather_parse(const char *json, weather_data_t *out)
{
    if (!json || !out) return false;
    memset(out, 0, sizeof(*out));
    out->temp_c   = NAN;
    out->humidity = -1;

    /* 必须查 code：HTTP 200 但 code=400 也是失败（秘钥错、地名查不到） */
    if (weather_json_code(json) != 200) return false;

    double v = 0;
    bool have_temp = false;

    /* 当前温度：优先 nowinfo.temperature，退回白天温度 wd1 */
    if (get_num_lenient(json, "nowinfo.temperature", &v)) {
        out->temp_c = (float)v;
        have_temp = true;
    } else if (get_num_lenient(json, "wd1", &v)) {
        out->temp_c = (float)v;
        have_temp = true;
    }

    /* 湿度：只要 nowinfo.humidity */
    if (get_num_lenient(json, "nowinfo.humidity", &v) && v >= 0 && v <= 100) {
        out->humidity = (int)v;
    }

    /* 天气文字：weather1 是白天，weather2 是夜间；拼接成"晴转多云"更接近官方表述。
     * 两者相同（都是"多云"）时不重复拼接。 */
    char w1[13] = { 0 }, w2[13] = { 0 };   /* 天气词最长约 8 个汉字 */
    json_get_str(json, "weather1", w1, sizeof(w1));
    json_get_str(json, "weather2", w2, sizeof(w2));
    if (w1[0] && w2[0] && strcmp(w1, w2) != 0) {
        snprintf(out->weather, sizeof(out->weather), "%s转%s", w1, w2);
    } else {
        snprintf(out->weather, sizeof(out->weather), "%s", w1[0] ? w1 : w2);
    }

    /* 省市：优先 sheng/shi，退回 name（直辖市常常只有 name） */
    get_str_any(json, "sheng", NULL, out->sheng, sizeof(out->sheng));
    get_str_any(json, "shi", "name", out->shi, sizeof(out->shi));

    /* 数据时间（原样保留，UI 只当小字展示，不做解析） */
    get_str_any(json, "nowinfo.uptime", NULL, out->uptime, sizeof(out->uptime));

    return have_temp;
}

bool ip_loc_parse(const char *json, ip_loc_t *out)
{
    if (!json || !out) return false;
    memset(out, 0, sizeof(*out));

    if (weather_json_code(json) != 200) return false;

    get_str_any(json, "sheng", NULL, out->sheng, sizeof(out->sheng));
    get_str_any(json, "shi",   NULL, out->shi,   sizeof(out->shi));
    get_str_any(json, "isp",   NULL, out->isp,   sizeof(out->isp));

    /* 省市都取不到 → 视为失败，不要返回一个空定位结果让上层误以为成功 */
    return out->sheng[0] != '\0' || out->shi[0] != '\0';
}
