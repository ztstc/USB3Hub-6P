#pragma once
/**
 * @file ota_channel.h
 * @brief 升级通道 URL 拼装（纯函数，可 host 单测）
 *
 * 抽出来的理由：
 *   URL 拼装看着简单，但漏一个斜杠、多一个斜杠、忘了去尾斜杠，
 *   表现都是"请求 404，UI 报网络失败"。排查时会去查 WiFi、查 DNS，
 *   而真正原因是字符串少了一个字符 —— 屏上完全看不出来。
 *   这里不含 ESP-IDF 依赖，host gcc 直接能测。
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>

/**
 * @brief 由基础地址 + 通道拼出 manifest 的完整 URL。
 *
 * 约定仓库布局：<base>/<channel>/release/manifest.json
 *
 * 处理细节（都是有单测覆盖的）：
 *   · 基础地址末尾的 '/' 会被去掉，避免拼出双斜杠
 *     （有些服务器对 "//release" 会 404，有些不会 —— 不能赌）
 *   · base 为空或通道为空时返回 false
 *   · 缓冲区不够时返回 false，**不截断**（截断的 URL 一定 404，
 *     不如让调用方明确知道失败）
 *
 * @param base  基础地址，如 https://raw.githubusercontent.com/o/r/main
 * @param ch    通道名，如 "hub" / "demo"
 * @param out   输出缓冲
 * @param cap   out 容量
 * @return true = 成功；false = 参数非法或缓冲不足
 */
static inline bool ota_manifest_url(const char *base, const char *ch,
                                    char *out, size_t cap)
{
    if (!base || !ch || !out || cap < 8) return false;
    if (!base[0] || !ch[0]) return false;

    /* 去掉末尾所有 '/' */
    char b[200];
    size_t bn = strlen(base);
    if (bn >= sizeof(b)) return false;          /* 基础地址过长，拒绝 */
    memcpy(b, base, bn + 1);
    while (bn > 0 && b[bn - 1] == '/') b[--bn] = '\0';
    if (bn == 0) return false;                  /* 全是斜杠 */

    /* 拼装：b + "/" + ch + "/release/manifest.json" */
    const char *tail = "/release/manifest.json";
    size_t need = bn + 1 + strlen(ch) + strlen(tail) + 1;

    if (need > cap) return false;               /* 不截断，直接失败 */

    snprintf(out, cap, "%s/%s%s", b, ch, tail);
    return true;
}
