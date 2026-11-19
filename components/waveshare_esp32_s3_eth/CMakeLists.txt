idf_component_register(
    SRCS "waveshare_esp32_s3_eth.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_eth esp_driver_gpio esp_driver_spi
    PRIV_REQUIRES esp_driver_rmt esp_hw_support
)
