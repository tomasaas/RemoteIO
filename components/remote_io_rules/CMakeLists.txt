idf_component_register(
    SRCS "interlocks.c" "interlock_report.c" "ota_decide.c" "crash_rules.c"
         "settings_request.c"
    INCLUDE_DIRS "include"
    REQUIRES json esp_system esp_netif
    PRIV_REQUIRES bootloader_support esp_app_format esp_timer
)
