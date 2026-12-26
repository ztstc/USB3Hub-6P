#ifndef LV_CONF_H
#define LV_CONF_H

/* 最小化配置：只覆盖必要的宏，其余走 LVGL 默认值 */
#define LV_COLOR_DEPTH          16
#define LV_USE_OS               LV_OS_NONE

#define LV_USE_STDLIB_MALLOC    LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING    LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_CLIB

#define LV_DEF_REFR_PERIOD      16
#define LV_DPI_DEF              240

#define LV_USE_LOG              0
#define LV_USE_ASSERT_NULL      1
#define LV_USE_ASSERT_MALLOC    0

#define LV_USE_FLEX             1
#define LV_USE_GRID             1
#define LV_USE_ARC              1   /* 开机按钮长按进度环 */
#define LV_USE_BAR              1
#define LV_USE_IMAGE            1
#define LV_USE_IMAGEBUTTON      1   /* 开机按钮本体 */

#define LV_FONT_MONTSERRAT_14   1
#define LV_FONT_DEFAULT         &lv_font_montserrat_14

#define LV_USE_THEME_DEFAULT    0
#define LV_USE_THEME_SIMPLE     0

#endif
