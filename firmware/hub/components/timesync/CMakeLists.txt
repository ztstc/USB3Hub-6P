idf_component_register(
    SRCS "src/timesync.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_netif netwifi esp_http_client esp-tls
)
