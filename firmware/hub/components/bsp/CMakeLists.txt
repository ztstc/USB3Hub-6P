idf_component_register(
    SRCS
        "src/bsp_board.c"
        "src/bsp_i2c.c"
        "src/bsp_hub.c"
        "src/bsp_monitor.c"
        "src/bsp_mon_hist.c"
        "src/bsp_demo_data.c"
        "src/lcd_colortest.c"
        "src/bsp_power.c"
        "src/bsp_display.c"
        "src/bsp_touch.c"
    INCLUDE_DIRS "include"
    # ESP-IDF 6.0：driver 是聚合组件、不再转发头文件，
    # 用到哪个外设就必须显式依赖对应的 esp_driver_xxx 组件
    REQUIRES esp_driver_gpio esp_driver_ledc esp_driver_spi esp_driver_i2c
             esp_lcd esp_lcd_touch esp_timer nvs_flash
)
