file(GLOB UI_FONT_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/fonts/*.c")

idf_component_register(
    SRCS
        "src/ui_core.c"
        "src/ui_boot.c"
        "src/ui_indev.c"
        "src/ui_pages.c"
        "src/ui_widgets.c"
        "src/ui_status_pill.c"
        "src/ui_shell.c"
        "src/ui_state.c"
        "src/ui_actions.c"
        "src/ui_lv_mem.c"
        "src/ui_cpu_stat.c"
        "src/ui_perf.c"
        # 6 个主页面
        "src/ui_page_idle.c"
        "src/ui_page_ports.c"
        "src/ui_page_wave.c"
        "src/ui_page_perf.c"
        "src/ui_page_wol.c"
        "src/ui_page_settings.c"
        "src/ui_page_deepseek.c"
        "src/ui_page_calendar.c"
        "src/ui_page_whale.c"
        "src/ui_page_music.c"
        "src/ui_page_spectrum.c"
        "src/ui_music_icons.c"
        "src/ui_ota_status.c"
        # 子页
        "src/ui_pages_sub.c"
        "src/ui_pages_wifi.c"
        "src/ui_pages_weather.c"
        "src/ui_pages_update.c"
        # 开机按钮位图（由 sim/make_wake_img.py 生成，与模拟器同一份数据）
        "src/wake_img.c"
        # DeepSeek 大肥鱼三态图片（由 tmp/make_whale_img.py 生成）
        "src/whale_img.c"
    # 中文点阵字库（sim/make-fonts.sh 生成，14 套）
    ${UI_FONT_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES bsp lvgl weather netwifi wol ota hostlink timesync dsh_status
    # heap_caps 用于 LVGL 自定义分配器；nvs_flash 存界面偏好
    PRIV_REQUIRES esp_timer freertos esp_app_format heap nvs_flash
)
