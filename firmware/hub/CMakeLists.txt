# USB3.0 智能 Hub 固件（ESP32-S3 / ESP-IDF v6.0）
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# 版本号会编进 esp_app_desc.version，OTA 用它比对
set(PROJECT_VER "0.9.58")

# ── 工程名按板型区分，同时决定 esp_app_desc.project_name ─────────
#
# 为什么必须让两个版本的名字不同：
#   OTA 的 manifest 里带 project 字段，固件会拿它和本机 project_name 比对，
#   不一致就拒绝安装。这是防止"把 demo 版刷到正式板"的最后一道护栏 ——
#   那种故障看起来很健康（能开机、能滑动、背光亮），只是电流全是假的，
#   排查成本极高。
#
# 副作用（可接受且有意为之）：
#   · 产物名跟着变：usbhub.bin / usbhub_demo.bin
#     两个版本的 bin 在 build 目录里不会互相覆盖，发布时也不会拿错
#   · 分区表、flash_args 不含工程名，不受影响
#
# CONFIG_BSP_BOARD_OSPTEK 由 sdkconfig 决定，但 project() 必须在
# 读取 sdkconfig 之前调用 —— 所以这里直接读 sdkconfig.defaults 与现有
# sdkconfig 的文本。简单可靠，不需要额外机制。
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig" _sdk_lines)
set(IS_DEMO OFF)
foreach(_l IN LISTS _sdk_lines)
    if(_l STREQUAL "CONFIG_BSP_BOARD_OSPTEK=y")
        set(IS_DEMO ON)
    endif()
endforeach()

if(IS_DEMO)
    message(STATUS "构建目标：OSPTEK demo 板（project=usbhub_demo）")
    set(APP_PROJECT_NAME usbhub_demo)
else()
    message(STATUS "构建目标：自绘 HUB 主板（project=usbhub）")
    set(APP_PROJECT_NAME usbhub)
endif()

project(${APP_PROJECT_NAME})

# ── LVGL 性能角标的 CPU% 数据源 ──────────────────────────────
# LVGL 默认用 lv_timer_get_idle()，那只反映"lv_timer_handler 自己剩多少空",
# 与整机 CPU 无关（屏上写 30% 时 CPU 可能已跑满）。这里把它换成
# ui_cpu_get_idle_percent()（FreeRTOS 运行时间统计算出真实占用，见
# components/ui/src/ui_cpu_stat.c）。
#
# 做法说明：lv_sysmon.c 里是以
#     uint32_t LV_SYSMON_GET_IDLE(void);
# 这样的块作用域声明来引用它，链接期按名字解析。所以用编译宏把
# 宏名替换成我们的函数名即可，不需要改托管组件源码。
# 用 add_compile_definitions 的组件级变体不可行（component_compile_definitions
# 只能在组件自己的 CMakeLists 里调，那时 lvgl 已经构建完了）。
# 直接在 CMakeLists 末尾给该 target 追加私有定义最直接。
#
# ⚠ 必须用 PRIVATE：lv_sysmon.c 是 lvgl 自己编译的单元，
# INTERFACE 只对下游消费者生效，对它无效。
#
# 此时 lvgl 的 target 名是 `__idf_lvgl__lvgl`（idf_component_register 创建）。
if(TARGET __idf_lvgl__lvgl)
    target_compile_definitions(__idf_lvgl__lvgl PRIVATE
        LV_SYSMON_GET_IDLE=ui_cpu_get_idle_percent)
else()
    message(WARNING "未找到 lvgl target，CPU 角标将回落到 LVGL 内部 idle 口径")
endif()
