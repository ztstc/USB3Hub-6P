idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES bsp ota netwifi timesync wol hostlink ui weather wcfg nvs_flash esp_timer
)
