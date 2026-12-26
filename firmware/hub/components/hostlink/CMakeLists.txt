idf_component_register(
    SRCS "src/hostlink.c" "src/json_lite.c"
    INCLUDE_DIRS "include"
    REQUIRES bsp netwifi wol ui dsh_status esp_driver_usb_serial_jtag esp_app_format app_update nvs_flash esp_timer lvgl espressif__esp_tinyusb
    # UART0 调试命令通道（demo 板只有 CH343，USB CDC 枚举不出来）
    # wcfg：上位机 cfg 帧要读写 apihz 天气凭据（wcfg_set / 脱敏）
    PRIV_REQUIRES esp_driver_uart wcfg ota
)
