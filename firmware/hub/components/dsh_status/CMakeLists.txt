idf_component_register(
    SRCS "src/dsh_status.c" "src/dsh_status_wire.c"
    INCLUDE_DIRS "include"
    REQUIRES lwip esp_netif
    PRIV_REQUIRES freertos esp_timer
)
