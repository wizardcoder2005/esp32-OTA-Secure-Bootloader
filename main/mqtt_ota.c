#include "mqtt_ota.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "mqtt_client.h"
#include "device_identity.h"
#include "ota_manager.h"

#define MQTT_CONNECTED_BIT   BIT0
#define MQTT_TOPIC_MAX_LEN   96
#define MQTT_PAYLOAD_MAX_LEN 768

static const char *TAG = "MQTT_OTA";

static esp_mqtt_client_handle_t s_client = NULL;
static EventGroupHandle_t s_mqtt_event_group = NULL;

static char s_client_id[32];
static char s_cmd_device_topic[MQTT_TOPIC_MAX_LEN];
static char s_cmd_group_topic[MQTT_TOPIC_MAX_LEN];
static char s_status_topic[MQTT_TOPIC_MAX_LEN];
static char s_lwt_payload[128];

/* Extracts a JSON string value for "key": "value" into out_buf. */
static bool json_extract_string(const char *json, const char *key, char *out_buf, size_t out_len)
{
    if (json == NULL || key == NULL || out_buf == NULL || out_len == 0) {
        return false;
    }

    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);

    const char *pos = strstr(json, pattern);
    if (pos == NULL) {
        return false;
    }

    pos += strlen(pattern);
    while (*pos != '\0' && isspace((unsigned char)*pos)) {
        pos++;
    }
    if (*pos != ':') {
        return false;
    }
    pos++;
    while (*pos != '\0' && isspace((unsigned char)*pos)) {
        pos++;
    }
    if (*pos != '"') {
        return false;
    }
    pos++;

    size_t i = 0;
    while (*pos != '\0' && *pos != '"' && i + 1 < out_len) {
        if (*pos == '\\' && *(pos + 1) != '\0') {
            pos++;
        }
        out_buf[i++] = *pos++;
    }
    if (*pos != '"') {
        return false;
    }

    out_buf[i] = '\0';
    return true;
}

/* Extracts a JSON boolean value for "key": true/false. */
static bool json_extract_bool(const char *json, const char *key, bool default_val)
{
    if (json == NULL || key == NULL) {
        return default_val;
    }

    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);

    const char *pos = strstr(json, pattern);
    if (pos == NULL) {
        return default_val;
    }

    pos += strlen(pattern);
    while (*pos != '\0' && isspace((unsigned char)*pos)) {
        pos++;
    }
    if (*pos != ':') {
        return default_val;
    }
    pos++;
    while (*pos != '\0' && isspace((unsigned char)*pos)) {
        pos++;
    }

    if (strncmp(pos, "true", 4) == 0) {
        return true;
    }
    if (strncmp(pos, "false", 5) == 0) {
        return false;
    }
    return default_val;
}

void mqtt_ota_publish_status(const char *state, const char *detail)
{
    if (s_client == NULL || s_mqtt_event_group == NULL) {
        return;
    }
    if ((xEventGroupGetBits(s_mqtt_event_group) & MQTT_CONNECTED_BIT) == 0) {
        return;
    }

    char payload[320];
    snprintf(payload, sizeof(payload),
             "{\"device_id\":\"%s\",\"mac\":\"%s\",\"group\":\"%s\","
             "\"version\":\"%s\",\"partition\":\"%s\","
             "\"state\":\"%s\",\"detail\":\"%s\"}",
             device_identity_get_id(),
             device_identity_get_mac_str(),
             device_identity_get_group(),
             device_identity_get_app_version(),
             device_identity_get_partition_label(),
             state != NULL ? state : "unknown",
             detail != NULL ? detail : "");

    esp_mqtt_client_publish(s_client, s_status_topic, payload, 0, 1, 1);
}

static void handle_ota_command(const char *payload)
{
    char target_id[32] = {0};
    if (json_extract_string(payload, "target", target_id, sizeof(target_id)) &&
        target_id[0] != '\0' &&
        strcmp(target_id, device_identity_get_id()) != 0) {
        ESP_LOGI(TAG, "Ignoring command addressed to target '%s'", target_id);
        return;
    }

    char url[512] = {0};
    if (!json_extract_string(payload, "url", url, sizeof(url))) {
        ESP_LOGW(TAG, "Received MQTT OTA payload without 'url' field");
        mqtt_ota_publish_status("failed", "missing_url");
        return;
    }

    char version[32] = {0};
    json_extract_string(payload, "version", version, sizeof(version));
    bool force = json_extract_bool(payload, "force", false);

    ESP_LOGI(TAG, "OTA command accepted -> URL: %s | version: %s | force: %s",
             url, version[0] ? version : "(any)", force ? "true" : "false");

    esp_err_t err = ota_manager_start_update(url, version, force);
    if (err == ESP_ERR_INVALID_STATE) {
        mqtt_ota_publish_status("busy", "ota_already_in_progress");
    } else if (err != ESP_OK) {
        mqtt_ota_publish_status("failed", esp_err_to_name(err));
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "Connected to MQTT broker as %s", s_client_id);
        xEventGroupSetBits(s_mqtt_event_group, MQTT_CONNECTED_BIT);

        esp_mqtt_client_subscribe(s_client, s_cmd_device_topic, 1);
        esp_mqtt_client_subscribe(s_client, s_cmd_group_topic, 1);
        ESP_LOGI(TAG, "Subscribed to '%s' and '%s'", s_cmd_device_topic, s_cmd_group_topic);

        mqtt_ota_publish_status("online", "ready");
        break;

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "Disconnected from MQTT broker");
        xEventGroupClearBits(s_mqtt_event_group, MQTT_CONNECTED_BIT);
        break;

    case MQTT_EVENT_DATA:
        if (event->current_data_offset == 0 && event->total_data_len == event->data_len &&
            event->data_len > 0 && event->data_len < MQTT_PAYLOAD_MAX_LEN) {
            char topic[MQTT_TOPIC_MAX_LEN];
            char payload[MQTT_PAYLOAD_MAX_LEN];

            size_t tlen = (size_t)event->topic_len < sizeof(topic) - 1 ?
                          (size_t)event->topic_len : sizeof(topic) - 1;
            memcpy(topic, event->topic, tlen);
            topic[tlen] = '\0';

            memcpy(payload, event->data, (size_t)event->data_len);
            payload[event->data_len] = '\0';

            ESP_LOGI(TAG, "MQTT message on '%s': %s", topic, payload);
            handle_ota_command(payload);
        } else {
            ESP_LOGW(TAG, "Unsupported or oversized MQTT payload (%d bytes)", event->total_data_len);
        }
        break;

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "MQTT_EVENT_ERROR (type=%d)",
                 event->error_handle != NULL ? event->error_handle->error_type : -1);
        break;

    default:
        break;
    }
}

esp_err_t mqtt_ota_start(void)
{
    if (s_client != NULL) {
        return ESP_OK;
    }

    s_mqtt_event_group = xEventGroupCreate();
    if (s_mqtt_event_group == NULL) {
        return ESP_ERR_NO_MEM;
    }

    const char *dev_id = device_identity_get_id();
    const char *group = device_identity_get_group();

    snprintf(s_client_id, sizeof(s_client_id), "esp32-%s", dev_id);
    snprintf(s_cmd_device_topic, sizeof(s_cmd_device_topic), "ota/device/%s/cmd", dev_id);
    snprintf(s_cmd_group_topic, sizeof(s_cmd_group_topic), "ota/group/%s/cmd", group);
    snprintf(s_status_topic, sizeof(s_status_topic), "ota/device/%s/status", dev_id);
    snprintf(s_lwt_payload, sizeof(s_lwt_payload),
             "{\"device_id\":\"%s\",\"state\":\"offline\"}", dev_id);

    ota_manager_set_status_callback(mqtt_ota_publish_status);

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = CONFIG_OTA_MQTT_BROKER_URI,
        .credentials.client_id = s_client_id,
        .session.last_will = {
            .topic = s_status_topic,
            .msg = s_lwt_payload,
            .msg_len = (int)strlen(s_lwt_payload),
            .qos = 1,
            .retain = 1,
        },
    };

    if (strncmp(CONFIG_OTA_MQTT_BROKER_URI, "mqtts://", 8) == 0) {
        mqtt_cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
    }

    if (strlen(CONFIG_OTA_MQTT_USERNAME) > 0) {
        mqtt_cfg.credentials.username = CONFIG_OTA_MQTT_USERNAME;
    }
    if (strlen(CONFIG_OTA_MQTT_PASSWORD) > 0) {
        mqtt_cfg.credentials.authentication.password = CONFIG_OTA_MQTT_PASSWORD;
    }

    s_client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_client == NULL) {
        ESP_LOGE(TAG, "Failed to initialize MQTT client");
        return ESP_FAIL;
    }

    ESP_ERROR_CHECK(esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL));
    ESP_ERROR_CHECK(esp_mqtt_client_start(s_client));

    ESP_LOGI(TAG, "MQTT client started -> Broker: %s", CONFIG_OTA_MQTT_BROKER_URI);
    return ESP_OK;
}

bool mqtt_ota_wait_connected(uint32_t timeout_ms)
{
    if (s_mqtt_event_group == NULL) {
        return false;
    }
    EventBits_t bits = xEventGroupWaitBits(s_mqtt_event_group,
                                           MQTT_CONNECTED_BIT,
                                           pdFALSE,
                                           pdTRUE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & MQTT_CONNECTED_BIT) != 0;
}
