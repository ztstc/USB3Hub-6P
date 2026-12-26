#pragma once
/**
 * @file ui_fonts.h
 * @brief 中文点阵字库声明
 *
 * 这些字模由 sim/make-fonts.sh 生成（源真字体：Segoe UI / Deng / Dengb），
 * 与 sim/main.c 用的是同一批，所以页面代码搬过来时字体名不用改。
 *
 * 体积：14 套合计约 405 KB 字模数据（4 MB app 分区够用，剩 ~68%）。
 * 字号阶梯与用途：
 *   fontl_62  62px 细体  待机页大时钟（数字、冒号、'-'）
 *   font_34 / fontb_34   34px 温度 / 配对码（只含数字）
 *   font_24 / fontb_24   24px 二级数值
 *   font_20 / fontb_20   20px 端口速率（fontb_20 含「仅供电/过载/空闲」等端口词）
 *   fontb_16p 16px 粗体  端口格「空闲/限流」，中文用 Dengb 才与 Semibold 对齐
 *   font_16 / fontb_16   16px 正文 / 标题
 *   font_14 / fontb_14   14px 次要标题
 *   font_12 / fontb_12   12px 标签（最常用）
 */

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t font_12;
extern const lv_font_t font_14;
extern const lv_font_t font_16;
extern const lv_font_t font_20;
extern const lv_font_t font_24;
extern const lv_font_t font_34;
extern const lv_font_t fontl_62;

extern const lv_font_t fontb_12;
extern const lv_font_t fontb_14;
extern const lv_font_t fontb_16;
extern const lv_font_t fontb_16p;   /* 16px 粗体中文（端口状态词） */
extern const lv_font_t fontb_16_ovc; /* 专用 4 字粗体字模：过流保护，避免 12px 过小 */
extern const lv_font_t fontb_20;
extern const lv_font_t fontb_24;
extern const lv_font_t fontb_34;    /* 配对码四位数字 */

#ifdef __cplusplus
}
#endif
