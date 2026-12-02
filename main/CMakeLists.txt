idf_component_register(SRCS "main.c"
                            "ota_manager.c"
                            "device_identity.c"
                            "mqtt_ota.c"
                            "emergency_isr.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_https_ota
                             esp_http_client
                             nvs_flash
                             app_update
                             esp_partition
                             esp_driver_gpio
                             esp_wifi
                             esp_netif
                             esp_event
                             esp_app_format
                             esp_hw_support
                             mbedtls
                             mqtt)
