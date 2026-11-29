#include "ota_manager.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_system.h"

#define OTA_FIRMWARE_URL    "http://10.0.2.2:8070/ota_update.bin"
#define OTA_TASK_STACK_SIZE 8192
#define OTA_TASK_PRIORITY   5

static const char *TAG = "OTA_MANAGER";

static void advanced_ota_task(void *pvParameter)
{
    (void)pvParameter;
    ESP_LOGI(TAG, "Starting OTA update task. Target URL: %s", OTA_FIRMWARE_URL);

    esp_http_client_config_t http_config = {
        .url = OTA_FIRMWARE_URL,
        .timeout_ms = 5000,
        .keep_alive_enable = true,
    };

    esp_https_ota_config_t ota_config = {
        .http_config = &http_config,
    };

    esp_err_t ret = esp_https_ota(&ota_config);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "OTA update succeeded. Rebooting into new partition...");
        esp_restart();
    } else {
        ESP_LOGE(TAG, "OTA update failed: %s", esp_err_to_name(ret));
    }

    vTaskDelete(NULL);
}

void start_ota_update_task(void)
{
    BaseType_t status = xTaskCreate(
        advanced_ota_task,
        "advanced_ota_task",
        OTA_TASK_STACK_SIZE,
        NULL,
        OTA_TASK_PRIORITY,
        NULL
    );

    if (status != pdPASS) {
        ESP_LOGE(TAG, "Failed to create advanced_ota_task");
    }
}
