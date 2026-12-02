#include "device_identity.h"

#include <stdio.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"

static const char *TAG = "DEVICE_ID";

static char s_device_id[13] = "000000000000";
static char s_mac_str[18] = "00:00:00:00:00:00";
static const char *s_partition_label = "unknown";
static const esp_app_desc_t *s_app_desc = NULL;

esp_err_t device_identity_init(void)
{
    uint8_t mac[6] = {0};
    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read STA MAC: %s", esp_err_to_name(err));
        return err;
    }

    snprintf(s_device_id, sizeof(s_device_id),
             "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    snprintf(s_mac_str, sizeof(s_mac_str),
             "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    s_app_desc = esp_app_get_description();

    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running != NULL) {
        s_partition_label = running->label;
    }

    ESP_LOGI(TAG, "Device ID: %s | MAC: %s | Group: %s | App: %s v%s | Slot: %s",
             s_device_id,
             s_mac_str,
             device_identity_get_group(),
             device_identity_get_project_name(),
             device_identity_get_app_version(),
             s_partition_label);

    return ESP_OK;
}

const char *device_identity_get_id(void)
{
    return s_device_id;
}

const char *device_identity_get_mac_str(void)
{
    return s_mac_str;
}

const char *device_identity_get_group(void)
{
#ifdef CONFIG_OTA_DEVICE_GROUP
    return CONFIG_OTA_DEVICE_GROUP;
#else
    return "default";
#endif
}

const char *device_identity_get_app_version(void)
{
    return (s_app_desc != NULL) ? s_app_desc->version : "0.0.0";
}

const char *device_identity_get_project_name(void)
{
    return (s_app_desc != NULL) ? s_app_desc->project_name : "unknown";
}

const char *device_identity_get_partition_label(void)
{
    return s_partition_label;
}
