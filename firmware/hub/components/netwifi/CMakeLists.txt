idf_component_register(
    SRCS "src/netwifi.c" "src/netwifi_captive.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_wifi esp_netif esp_event nvs_flash esp_http_server esp_hw_support wol esp_timer weather wcfg
)
