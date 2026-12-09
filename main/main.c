#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "device_identity.h"
#include "emergency_isr.h"
#include "mqtt_ota.h"

#define WIFI_CONNECTED_BIT    BIT0
#define WIFI_FAIL_BIT         BIT1
#define OTA_VERIFY_MAX_BOOTS  3
#define NVS_OTA_NAMESPACE     "ota_verify"
#define NVS_BOOT_CNT_KEY      "boot_cnt"

static const char *TAG = "MAIN";

static EventGroupHandle_t s_wifi_event_group = NULL;
static volatile int s_retry_num = 0;
static volatile bool s_pending_verify = false;

static void reset_pending_boot_count(void)
{
    nvs_handle_t handle;
    if (nvs_open(NVS_OTA_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, NVS_BOOT_CNT_KEY, 0);
        nvs_commit(handle);
        nvs_close(handle);
    }
}

static uint8_t increment_pending_boot_count(void)
{
    uint8_t count = 0;
    nvs_handle_t handle;
    if (nvs_open(NVS_OTA_NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
        (void)nvs_get_u8(handle, NVS_BOOT_CNT_KEY, &count);
        if (count < UINT8_MAX) {
            count++;
        }
        nvs_set_u8(handle, NVS_BOOT_CNT_KEY, count);
        nvs_commit(handle);
        nvs_close(handle);
    }
    return count;
}

static void confirm_ota_valid(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running == NULL) {
        return;
    }

    ESP_LOGI(TAG, "Self-check passed on '%s'; confirming valid OTA image", running->label);
    reset_pending_boot_count();
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        s_pending_verify = false;
    } else {
        ESP_LOGE(TAG, "Failed to confirm valid OTA image: %s", esp_err_to_name(err));
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
        if (s_retry_num < CONFIG_OTA_WIFI_MAX_RETRY) {
            s_retry_num++;
            ESP_LOGW(TAG, "Wi-Fi disconnected; retrying (%d/%d)...",
                     s_retry_num, CONFIG_OTA_WIFI_MAX_RETRY);
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Wi-Fi Got IP: " IPSTR " (GW: " IPSTR ")",
                 IP2STR(&event->ip_info.ip), IP2STR(&event->ip_info.gw));
        s_retry_num = 0;
        xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT);
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static esp_err_t wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();
    if (s_wifi_event_group == NULL) {
        return ESP_ERR_NO_MEM;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, CONFIG_OTA_WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, CONFIG_OTA_WIFI_PASSWORD, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode =
        (strlen(CONFIG_OTA_WIFI_PASSWORD) > 0) ? WIFI_AUTH_WPA_WPA2_PSK : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID '%s'...", CONFIG_OTA_WIFI_SSID);
    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                           WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE,
                                           pdFALSE,
                                           pdMS_TO_TICKS(30000));

    if (bits & WIFI_CONNECTED_BIT) {
        return ESP_OK;
    }

    ESP_LOGW(TAG, "Initial Wi-Fi connection timed out for SSID '%s'; continuing in background",
             CONFIG_OTA_WIFI_SSID);
    return ESP_FAIL;
}

static void network_monitor_task(void *pvParameter)
{
    (void)pvParameter;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        EventBits_t bits = xEventGroupGetBits(s_wifi_event_group);
        if ((bits & WIFI_CONNECTED_BIT) == 0) {
            ESP_LOGI(TAG, "Attempting background Wi-Fi reconnect...");
            s_retry_num = 0;
            xEventGroupClearBits(s_wifi_event_group, WIFI_FAIL_BIT);
            esp_wifi_connect();
            continue;
        }

        if (!mqtt_ota_is_started()) {
            ESP_LOGI(TAG, "Wi-Fi recovered; starting MQTT OTA client...");
            if (mqtt_ota_start() == ESP_OK) {
                mqtt_ota_wait_connected(15000);
            }
        }

        if (s_pending_verify && mqtt_ota_is_connected() && !emergency_isr_is_triggered()) {
            confirm_ota_valid();
        }
    }
}

static void evaluate_pending_ota_image(bool wifi_ok, bool mqtt_ok)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;

    if (running == NULL || esp_ota_get_state_partition(running, &ota_state) != ESP_OK) {
        return;
    }

    if (ota_state != ESP_OTA_IMG_PENDING_VERIFY) {
        return;
    }

    s_pending_verify = true;

    if (emergency_isr_is_triggered()) {
        ESP_LOGE(TAG, "Emergency triggered during verification on '%s'; rolling back!",
                 running->label);
        esp_ota_mark_app_invalid_rollback_and_reboot();
        return;
    }

    if (wifi_ok && mqtt_ok) {
        confirm_ota_valid();
        return;
    }

    uint8_t boot_attempts = increment_pending_boot_count();
    if (boot_attempts >= OTA_VERIFY_MAX_BOOTS) {
        ESP_LOGE(TAG, "Self-check failed on '%s' after %u boot attempts; rolling back!",
                 running->label, boot_attempts);
        esp_ota_mark_app_invalid_rollback_and_reboot();
    } else {
        ESP_LOGW(TAG, "Pending OTA image '%s' awaiting network/MQTT (attempt %u/%u)",
                 running->label, boot_attempts, OTA_VERIFY_MAX_BOOTS);
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated or version mismatch; erasing and re-initializing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    ESP_ERROR_CHECK(device_identity_init());
    ESP_ERROR_CHECK(emergency_isr_init());

    bool wifi_ok = (wifi_init_sta() == ESP_OK);
    bool mqtt_ok = false;

    if (wifi_ok && mqtt_ota_start() == ESP_OK) {
        mqtt_ok = mqtt_ota_wait_connected(20000);
    }

    evaluate_pending_ota_image(wifi_ok, mqtt_ok);

    BaseType_t mon_ok = xTaskCreate(network_monitor_task, "net_mon", 4096, NULL, 3, NULL);
    if (mon_ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create network_monitor_task");
    }

    ESP_LOGI(TAG, "System ready. Listening for targeted MQTT/HTTPS OTA commands.");
}
