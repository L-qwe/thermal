idf_component_register(SRC_DIRS "." "mlx" INCLUDE_DIRS "." "mlx"
    REQUIRES esp_driver_i2c esp_driver_ledc esp_lcd esp_timer esp_wifi nvs_flash esp_http_server
             esp_http_client app_update mqtt json bt esp_psram esp_netif esp_driver_gpio esp_app_format esp_event esp_system lwip
    EMBED_TXTFILES "../web/index.html" "../web/measure.html")

