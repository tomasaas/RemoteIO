idf_component_register(
    SRCS "main.c" "boot_button.c" "crash_guard.c" "facts_snapshot.c" "http_auth.c"
         "measurements.c" "network.c" "ota_info.c" "ota_trial.c" "ota_upload.c" "oxynor.c"
         "random_bytes.c" "self_test.c" "settings.c" "status_json.c" "web_server.c"
    INCLUDE_DIRS "."
    REQUIRES waveshare_esp32_s3_eth remote_io_rules app_update bootloader_support esp_app_format
             esp_driver_gpio esp_driver_uart esp_eth esp_event esp_http_client esp_http_server esp_hw_support
             esp_netif esp_partition esp_system esp_timer json lwip mbedtls nvs_flash
             espressif__esp-modbus
    EMBED_TXTFILES "index.html"  # Må også stå i platformio.ini (board_build.embed_txtfiles)
)
