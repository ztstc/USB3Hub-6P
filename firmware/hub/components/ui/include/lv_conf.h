#ifndef LV_CONF_H
#define LV_CONF_H

/* ============================================================
 * ⚠ 这个文件当前**不生效**，不要在这里改配置。
 *
 * LVGL 的 ESP-IDF 托管组件默认走自己的 Kconfig（sdkconfig 里
 * `CONFIG_LV_CONF_SKIP=y`），也就是说：
 *   - LVGL 忽略本文件，配置来自 `idf.py menuconfig` → Component config → LVGL
 *   - 想改任何 LVGL 行为（彩色深度、内存、控件开关、字体、日志），
 *     请改 Kconfig 项（CONFIG_LV_*），改完 `idf.py reconfigure` 再 build
 *
 * 本文件保留的唯一作用：防止有人误以为"改这里能生效"。
 * 曾经写过一整份配置在这里，结果完全不生效、白白浪费调试时间。
 *
 * 当前实际生效的关键值（来自 sdkconfig，核对日期 2026-12-06）：
 *   CONFIG_LV_COLOR_DEPTH_16=y         RGB565，匹配 AXS31E 面板
 *   CONFIG_LV_MEM_SIZE_KILOBYTES=64    LVGL 对象/样式开销，不含绘图缓冲
 *   CONFIG_LV_USE_FLEX=y               sim 的页面代码用了 flex
 *   CONFIG_LV_USE_CHART=y              波形页需要
 *   CONFIG_LV_USE_ARC=y               远程开机页的长按进度环
 *   CONFIG_LV_FONT_MONTSERRAT_14=y    自检页暂时用它；接真页面时换成
 *                                     由 sim/make-fonts.sh 生成的中文点阵
 *   CONFIG_LV_USE_LOG                 目前 **未开**，真机排障前建议打开
 *                                     （见 docs/ui接入骨架.md）
 * ============================================================ */

#endif
