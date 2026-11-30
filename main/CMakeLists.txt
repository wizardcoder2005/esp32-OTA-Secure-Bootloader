idf_component_register(SRCS "main.c" "ota_manager.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_https_ota esp_http_client nvs_flash app_update esp_eth esp_netif esp_event)