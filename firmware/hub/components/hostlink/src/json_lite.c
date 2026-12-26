/**
 * @file json_lite.c
 * @brief 极简 JSON 取值器实现（详见 json_lite.h 的能力边界）
 */

#include "json_lite.h"

#include <string.h>
#include <stdlib.h>
#include <ctype.h>

/** 跳过以 p（指向开引号）开始的字符串，返回闭引号后一位；未闭合返回 NULL */
static const char *skip_string(const char *p)
{
    if (*p != '"') return NULL;
    p++;
    while (*p) {
        if (*p == '\\' && p[1]) {
            p += 2;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return NULL;
}

/**
 * 在本层对象里找 "key" 的值起点。
 *
 * 两条约束，缺一不可：
 * 1. 只把「闭引号后紧跟冒号」的字符串当作 key，这样 SSID 的值里出现
 *    "usage" 之类的字样不会被误当成键。
 * 2. 只认本层（depth == 0）的键，遇到本层的 '}' 立即放弃。否则查
 *    "cpu.temp" 会越过 cpu 的收尾括号一路扫到后面 gpu 里的 "temp"，
 *    把不存在的键当成存在——性能页就会显示上一帧的残留温度。
 */
static const char *find_key(const char *obj, const char *key, size_t klen)
{
    if (!obj || *obj != '{') return NULL;

    const char *p = obj + 1;   /* 跳过本层的 '{' */
    int depth = 0;             /* 已进入的嵌套层数，0 = 本层 */

    while (*p) {
        if (*p == '"') {
            const char *kstart = p + 1;
            const char *kend   = skip_string(p);
            if (!kend) return NULL;

            /* 嵌套层里的字符串（key 或 value）一律跳过，不参与匹配 */
            if (depth > 0) {
                p = kend;
                continue;
            }

            const char *q = kend;
            while (*q == ' ' || *q == '\t') q++;

            if (*q == ':' && (size_t)((kend - 1) - kstart) == klen &&
                strncmp(kstart, key, klen) == 0) {
                q++;
                while (*q == ' ' || *q == '\t') q++;
                return q;
            }
            p = kend;
            continue;
        }

        if (*p == '{' || *p == '[') {
            depth++;
            p++;
            continue;
        }

        if (*p == '}' || *p == ']') {
            /* depth == 0 意味着这是本层对象的收尾，键不在这里 */
            if (depth == 0) return NULL;
            depth--;
            p++;
            continue;
        }

        p++;
    }
    return NULL;
}

/** 取数组第 idx 个元素（元素为对象或数组；标量不支持，协议里用不到） */
static const char *nth_element(const char *arr, int idx)
{
    if (*arr != '[') return NULL;

    const char *p = arr + 1;
    int depth = 0;
    int n = 0;

    while (*p) {
        if (*p == '"') {
            p = skip_string(p);
            if (!p) return NULL;
            continue;
        }
        if (*p == '{' || *p == '[') {
            if (depth == 0) {
                if (n == idx) return p;
                n++;
            }
            depth++;
            p++;
            continue;
        }
        if (*p == '}' || *p == ']') {
            depth--;
            p++;
            if (depth < 0) return NULL;
            continue;
        }
        p++;
    }
    return NULL;
}

/** 按 "cpu.usage" / "gpu.0.usage" 逐段下钻，返回值起点 */
static const char *resolve(const char *json, const char *path)
{
    const char *cur = json;
    const char *seg = path;
    char key[32];

    while (cur && seg && *seg) {
        const char *dot = strchr(seg, '.');
        size_t len = dot ? (size_t)(dot - seg) : strlen(seg);
        if (len == 0 || len >= sizeof(key)) return NULL;

        memcpy(key, seg, len);
        key[len] = '\0';

        bool numeric = true;
        for (size_t i = 0; i < len; i++) {
            if (!isdigit((unsigned char)key[i])) {
                numeric = false;
                break;
            }
        }

        cur = numeric ? nth_element(cur, atoi(key))
                      : find_key(cur, key, len);

        seg = dot ? dot + 1 : NULL;
    }
    return cur;
}

bool json_get_str(const char *json, const char *path, char *out, size_t cap)
{
    if (!json || !path || !out || cap == 0) return false;

    const char *v = resolve(json, path);
    if (!v || *v != '"') return false;

    size_t n = 0;
    v++;

    while (*v && *v != '"') {
        char c = *v;
        if (c == '\\' && v[1]) {
            v++;
            switch (*v) {
            case 'n':  c = '\n'; break;
            case 't':  c = '\t'; break;
            case 'r':  c = '\r'; break;
            case '"':  c = '"';  break;
            case '\\': c = '\\'; break;
            case '/':  c = '/';  break;
            default:   c = *v;   break;
            }
        }
        if (n + 1 < cap) out[n++] = c;
        v++;
    }
    out[n] = '\0';
    return true;
}

bool json_get_num(const char *json, const char *path, double *out)
{
    const char *v = resolve(json, path);
    if (!v || *v == '"') return false;   /* 不把字符串当数字 */

    char *end = NULL;
    double d = strtod(v, &end);
    if (end == v) return false;

    if (out) *out = d;
    return true;
}

bool json_get_int(const char *json, const char *path, int *out)
{
    double d;
    if (!json_get_num(json, path, &d)) return false;
    if (out) *out = (int)d;
    return true;
}

bool json_get_bool(const char *json, const char *path, bool *out)
{
    const char *v = resolve(json, path);
    if (!v) return false;

    if (strncmp(v, "true", 4) == 0) {
        if (out) *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0) {
        if (out) *out = false;
        return true;
    }
    return false;
}

bool json_has(const char *json, const char *path)
{
    return resolve(json, path) != NULL;
}
