idf_component_register(
    SRCS "src/weather_conv.c" "src/weather_http.c"
    INCLUDE_DIRS "include"
    # hostlink 提供 json_lite.h（已支持一层嵌套，正好够 nowinfo.temperature）。
    # 这里借它的 public include 目录，但 weather 自身不调用 hostlink 的
    # USB CDC 功能，只是复用 JSON 取值器。
    # wcfg：天气凭据已拆成独立组件（hostlink 也要读写它，见 components/wcfg）。
    REQUIRES nvs_flash hostlink wcfg esp_http_client esp-tls
    PRIV_REQUIRES freertos esp_timer mbedtls
)
