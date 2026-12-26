idf_component_register(
    SRCS "src/ota.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_https_ota esp_http_client app_update nvs_flash esp-tls bsp
)
