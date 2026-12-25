idf_component_register(SRCS "main.c" "pump.c" "lzss.c" INCLUDE_DIRS "." PRIV_REQUIRES esp_driver_uart esp_hw_support esp_psram esp_timer)
