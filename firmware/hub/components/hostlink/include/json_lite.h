/**
 * @file json_lite.h
 * @brief 极简 JSON 取值器（不是通用解析库）
 *
 * 为什么手写：ESP-IDF 6.0 不内置 cJSON（OTA 组件已经踩过这个坑），
 * 为读几个字段引进第三方库不划算。
 *
 * 支持：
 *   - 顶层键 / 一层对象（"cpu.usage"）
 *   - 一层数组下标（"gpu.0.usage"）
 *   - 字符串转义 \" \\ \/ \n \t
 *
 * 不支持：多层嵌套、\uXXXX、注释、单引号。协议规范 §6 已约定上位机不得发送。
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 按路径取值，字符串写入 out
 *
 * @param json 单行 JSON（以 '{' 开头）
 * @param path 如 "t"、"id"、"gpu.0.name"
 * @return 找到且为字符串返回 true
 */
bool json_get_str(const char *json, const char *path, char *out, size_t cap);

/**
 * @brief 按路径取数值（整数/浮点均可）
 * @return 找到且为数字返回 true
 */
bool json_get_num(const char *json, const char *path, double *out);

/** @brief 按路径取整数（内部按 double 转换后截断） */
bool json_get_int(const char *json, const char *path, int *out);

/** @brief 按路径取布尔（只认 JSON 字面量 true / false） */
bool json_get_bool(const char *json, const char *path, bool *out);

/** @brief 路径是否存在（不关心类型） */
bool json_has(const char *json, const char *path);

#ifdef __cplusplus
}
#endif
