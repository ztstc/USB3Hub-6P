# apihz 天气凭据的持久化层（NVS + 脱敏）
#
# 单独拆成组件的唯一原因：**打破 hostlink ↔ weather 的循环依赖**。
#   · weather 依赖 hostlink 的 json_lite（天气 JSON 是嵌套对象）
#   · 上位机 cfg 又要写天气凭据（wcfg_set），若 hostlink 直接依赖 weather 就成环
# 把 wcfg 抽出来后：weather → wcfg，hostlink → wcfg，两边都干净。

idf_component_register(
    SRCS "src/weather_cfg.c"
    INCLUDE_DIRS "include"
    REQUIRES nvs_flash
    PRIV_REQUIRES freertos esp_timer
)
