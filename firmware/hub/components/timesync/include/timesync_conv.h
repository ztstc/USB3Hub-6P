#pragma once
/**
 * @file timesync_conv.h
 * @brief 编译期时间字符串解析（纯函数，header-only，可在 PC 上单测）
 *
 * 为什么单独抽出来：
 *   `__DATE__` 的格式是 "Dec  2 2026"——日不足两位时**用空格补齐**。
 *   这个函数解析错，后果是时钟跳到 1970 或某个奇怪年份，
 *   而现象（"屏幕时间不对"）离原因（"空格处理"）很远，所以要单测。
 *
 * 不做时区换算：只拆字段，mktime 由调用方在本机时区上下文里做。
 * header-only 是为了 host 单测能直接 include 驱动用的同一份代码。
 */

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int year;       /* 4 位，例如 2026 */
    int mon;        /* 1~12 */
    int day;        /* 1~31 */
    int hour;       /* 0~23 */
    int min;        /* 0~59 */
    int sec;        /* 0~59 */
} ts_parts_t;

/**
 * @brief 解析 "__DATE__" 与 "__TIME__"
 * @return false 表示格式不符或字段越界（调用方应视为"没有可用兜底时间"）
 *
 * 合法样例：
 *   "Dec  2 2026" + "11:32:51"   （日 < 10，两个空格）
 *   "Dec 12 2026" + "00:00:00"
 */
static inline bool ts_parse_build_time(const char *date, const char *time_str, ts_parts_t *out)
{
    static const char *mon_name[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };

    if (!date || !time_str || !out) return false;

    char m[8] = { 0 };
    ts_parts_t p = { 0 };

    /* %7s 吃掉可能的额外空格；日与年用 %d，跳过前导空格 */
    if (sscanf(date, "%7s %d %d", m, &p.day, &p.year) != 3) return false;
    if (sscanf(time_str, "%d:%d:%d", &p.hour, &p.min, &p.sec) != 3) return false;

    int mo = -1;
    for (int i = 0; i < 12; i++) {
        if (strcmp(m, mon_name[i]) == 0) { mo = i + 1; break; }
    }
    if (mo < 1) return false;
    p.mon = mo;

    /* 越界一律拒绝：宁可没有兜底，也不能给出一个错得离谱的时间 */
    if (p.year < 2020 || p.year > 2099) return false;
    if (p.day  < 1 || p.day  > 31)     return false;
    if (p.hour < 0 || p.hour > 23)     return false;
    if (p.min  < 0 || p.min  > 59)     return false;
    if (p.sec  < 0 || p.sec  > 60)     return false;   /* 闰秒 60 允许 */

    *out = p;
    return true;
}

/* ---------------- NTP 服务器列表过滤（纯函数） ----------------
 * 从 Kconfig 给的原始列表里挑出真正要用的服务器：
 *   跳过 NULL、跳过空串、跳过只有空白的串（Kconfig 里手滑多打空格很常见），
 *   其余原样（不复制，只借指针，调用方保证生命周期）。
 *
 * 抽成纯函数而不是内联在 timesync.c 里，是为了能用 host gcc 单测覆盖
 * "全空 / 部分空 / 带前后空格" 这些边界 —— 这类错误在真机上表现为
 * "SNTP 一直不成功"，日志里却看不出是哪个服务器地址坏了。
 */
#define TS_SRV_MAX 4

/**
 * @param raw    原始候选（数组元素可为 NULL）
 * @param raw_n  raw 的个数
 * @param out    输出数组，容量 >= TS_SRV_MAX
 * @param cap    out 容量
 * @return       实际选中个数（已裁剪到 cap）
 */
/* 这些缓冲用来存放"去掉尾随空白后"的串。
 * 为什么要单独缓冲：DNS 解析对尾随空格是敏感的（"ntp.aliyun.com " 解析会失败），
 * 而 Kconfig 里手打一个空格非常常见；不 trim 会让 SNTP 静默失败、
 * 日志里却打印出看起来完全正常的域名 —— 这种问题极难排查。 */
#define TS_SRV_NAME_MAX 64
static char s_srv_trim[TS_SRV_MAX][TS_SRV_NAME_MAX];

static inline size_t ts_srv_filter(char *const *raw, size_t raw_n,
                                   const char **out, size_t cap)
{
    size_t n = 0;
    if (!raw || !out || cap == 0) return 0;

    for (size_t i = 0; i < raw_n && n < cap; i++) {
        const char *p = raw[i];
        if (!p) continue;

        /* 跳前导空白 */
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) continue;

        /* 拷到缓冲并去掉尾随空白 */
        size_t len = strlen(p);
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        if (len == 0) continue;
        if (len >= TS_SRV_NAME_MAX) len = TS_SRV_NAME_MAX - 1;

        size_t slot = n % TS_SRV_MAX;
        memcpy(s_srv_trim[slot], p, len);
        s_srv_trim[slot][len] = '\0';
        out[n++] = s_srv_trim[slot];
    }
    return n;
}
