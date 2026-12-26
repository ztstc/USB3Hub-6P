#pragma once
/** 开机启动动画：在 main_screen 已建好后显示，结束后自动切回 main_screen。 */
#include "lvgl.h"

void ui_boot_start(lv_obj_t *main_screen);
