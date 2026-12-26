/**
 * @file dsh_status_wire.c
 * @brief Small tolerant parser for the fixed DSH HUB status protocol v1.
 *
 * This intentionally is not a general JSON parser. The packet is produced by
 * plugins/dsh-hub-status using JSON.stringify and only has flat scalar fields.
 */
#include "dsh_status_wire.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *p)
{
    while (p && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

/** Find a flat key and return the first byte of its value. */
static const char *find_value(const char *json, const char *key)
{
    char needle[32];
    int n = snprintf(needle, sizeof(needle), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(needle)) return NULL;

    const char *p = json;
    while ((p = strstr(p, needle)) != NULL) {
        const char *q = skip_ws(p + n);
        if (*q == ':') return skip_ws(q + 1);
        p += n;
    }
    return NULL;
}

static bool string_equals(const char *v, const char *expected)
{
    if (!v || *v != '"') return false;
    size_t n = strlen(expected);
    return strncmp(v + 1, expected, n) == 0 && v[n + 1] == '"';
}

static bool is_value_end(char c)
{
    return c == '\0' || c == ',' || c == '}' || isspace((unsigned char)c);
}

static bool read_bool(const char *v, bool *out)
{
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0 && is_value_end(v[4])) {
        *out = true;
        return true;
    }
    if (strncmp(v, "false", 5) == 0 && is_value_end(v[5])) {
        *out = false;
        return true;
    }
    return false;
}

static bool read_int(const char *v, int *out)
{
    if (!v || *v == '"' || *v == '\0') return false;
    char *end = NULL;
    long value = strtol(v, &end, 10);
    if (end == v || value < -2147483647L || value > 2147483647L) return false;
    if (!is_value_end(*end)) return false;
    *out = (int)value;
    return true;
}

bool dsh_status_wire_parse(const char *json, dsh_status_wire_t *out)
{
    if (!json || !out) return false;
    json = skip_ws(json);
    if (*json != '{') return false;
    size_t json_len = strlen(json);
    while (json_len > 0 && isspace((unsigned char)json[json_len - 1])) json_len--;
    if (json_len == 0 || json[json_len - 1] != '}') return false;

    if (!string_equals(find_value(json, "t"), "dsh_status")) return false;

    int version = 0;
    if (!read_int(find_value(json, "v"), &version) || version != 1) return false;

    bool working = false;
    int active = 0;
    int live = 0;
    int seq = 0;
    if (!read_bool(find_value(json, "working"), &working)) return false;
    if (!read_int(find_value(json, "active"), &active) || active < 0 || active > 255) return false;
    if (!read_int(find_value(json, "live"), &live) || live < 0 || live > 255) return false;

    const char *seq_value = find_value(json, "seq");
    if (seq_value && (!read_int(seq_value, &seq) || seq < 0)) return false;

    /* The counters and boolean come from the same local snapshot. If a buggy
     * or older peer contradicts itself, the count is the useful truth. */
    out->working = active > 0;
    out->active = (uint8_t)active;
    out->live = (uint8_t)live;
    out->seq = (uint32_t)seq;
    return true;
}
