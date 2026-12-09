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

static const char *skip_ws(const char *p)
{
    while (*p != '\0' && isspace((unsigned char)*p)) {
        p++;
    }
    return p;
}

static const char *skip_json_string(const char *p)
{
    if (*p != '"') {
        return p;
    }
    p++;
    while (*p != '\0') {
        if (*p == '\\' && *(p + 1) != '\0') {
            p += 2;
            continue;
        }
        if (*p == '"') {
            return p + 1;
        }
        p++;
    }
    return p;
}

/* Finds a top-level (depth == 1) JSON object key and returns a pointer to its value. */
static const char *json_find_top_level_value(const char *json, const char *key)
{
    if (json == NULL || key == NULL) {
        return NULL;
    }

    size_t key_len = strlen(key);
    const char *p = skip_ws(json);
    if (*p != '{') {
        return NULL;
    }

    int depth = 0;
    bool expecting_key = false;

    while (*p != '\0') {
        p = skip_ws(p);
        if (*p == '\0') {
            break;
        }

        if (*p == '{' || *p == '[') {
            if (*p == '{' && depth == 0) {
                expecting_key = true;
            }
            depth++;
            p++;
            continue;
        }
        if (*p == '}' || *p == ']') {
            depth--;
            expecting_key = false;
            if (depth <= 0) {
                break;
            }
            p++;
            continue;
        }
        if (*p == ',') {
            if (depth == 1) {
                expecting_key = true;
            }
            p++;
            continue;
        }
        if (*p == '"') {
            if (depth == 1 && expecting_key) {
                const char *kstart = p + 1;
                const char *kend = skip_json_string(p);
                if (kend > kstart && *(kend - 1) == '"') {
                    size_t tok_len = (size_t)(kend - 1 - kstart);
                    const char *after_key = skip_ws(kend);
                    if (*after_key == ':') {
                        const char *val = skip_ws(after_key + 1);
                        if (tok_len == key_len && strncmp(kstart, key, key_len) == 0) {
                            return val;
                        }
                        expecting_key = false;
                        p = after_key + 1;
                        continue;
                    }
                }
                p = kend;
                continue;
            }
            p = skip_json_string(p);
            expecting_key = false;
            continue;
        }

        expecting_key = false;
        p++;
    }

    return NULL;
}

static bool json_extract_string(const char *json, const char *key, char *out_buf, size_t out_len)
{
    if (out_buf == NULL || out_len == 0) {
        return false;
    }

    const char *pos = json_find_top_level_value(json, key);
    if (pos == NULL || *pos != '"') {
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

static bool json_extract_bool(const char *json, const char *key, bool default_val)
{
    const char *pos = json_find_top_level_value(json, key);
    if (pos == NULL) {
        return default_val;
    }

    if (strncmp(pos, "true", 4) == 0 &&
        (pos[4] == '\0' || pos[4] == ',' || pos[4] == '}' || isspace((unsigned char)pos[4]))) {
        return true;
    }
    if (strncmp(pos, "false", 5) == 0 &&
        (pos[5] == '\0' || pos[5] == ',' || pos[5] == '}' || isspace((unsigned char)pos[5]))) {
        return false;
    }
    return default_val;
}

static void sanitize_json_field(const char *src, char *dst, size_t dst_len)
{
    if (dst == NULL || dst_len == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }

    size_t i = 0;
    while (*src != '\0' && i + 1 < dst_len) {
        unsigned char c = (unsigned char)*src++;
        if (c == '"' || c == '\\') {
            dst[i++] = '\'';
        } else if (c < 0x20) {
            dst[i++] = ' ';
        } else {
            dst[i++] = (char)c;
        }
    }
    dst[i] = '\0';
}

void mqtt_ota_publish_status(const char *state, const char *detail)
{
    if (s_client == NULL || s_mqtt_event_group == NULL) {
        return;
    }
    if ((xEventGroupGetBits(s_mqtt_event_group) & MQTT_CONNECTED_BIT) == 0) {
        return;
    }

    char safe_state[48];
    char safe_detail[128];
    sanitize_json_field(state != NULL ? state : "unknown", safe_state, sizeof(safe_state));
    sanitize_json_field(detail != NULL ? detail : "", safe_detail, sizeof(safe_detail));

    char payload[384];
    snprintf(payload, sizeof(payload),
             "{\"device_id\":\"%s\",\"mac\":\"%s\",\"group\":\"%s\","
             "\"version\":\"%s\",\"partition\":\"%s\","
             "\"state\":\"%s\",\"detail\":\"%s\"}",
             device_identity_get_id(),
             device_identity_get_mac_str(),
             device_identity_get_group(),
             device_identity_get_app_version(),
             device_identity_get_partition_label(),
             safe_state,
             safe_detail);

    int msg_id = esp_mqtt_client_publish(s_client, s_status_topic, payload, 0, 1, 1);
    if (msg_id < 0) {
        ESP_LOGW(TAG, "Failed to publish status update");
    }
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
        ESP_LOGW(TAG, "Received MQTT OTA payload without valid 'url' string");
        mqtt_ota_publish_status("failed", "missing_or_invalid_url");
        return;
    }

    char version[32] = {0};
    json_extract_string(payload, "version", version, sizeof(version));
    bool force = json_extract_bool(payload, "force", false);

    ESP_LOGI(TAG, "OTA command accepted -> URL: %s | version: %s | force: %s",
             url, version[0] ? version : "(any)", force ? "true" : "false");

    esp_err_t err = ota_manager_start_update(url, version, force);
    if (err == ESP_ERR_INVALID_STATE) {
        mqtt_ota_publish_status("busy", "ota_busy_or_locked");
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
    case MQTT_EVENT_CONNECTED: {
        ESP_LOGI(TAG, "Connected to MQTT broker as %s", s_client_id);
        xEventGroupSetBits(s_mqtt_event_group, MQTT_CONNECTED_BIT);

        int sub1 = esp_mqtt_client_subscribe(s_client, s_cmd_device_topic, 1);
        int sub2 = esp_mqtt_client_subscribe(s_client, s_cmd_group_topic, 1);
        if (sub1 < 0 || sub2 < 0) {
            ESP_LOGE(TAG, "Failed to subscribe to OTA topics (%d, %d)", sub1, sub2);
        } else {
            ESP_LOGI(TAG, "Subscribed to '%s' and '%s'", s_cmd_device_topic, s_cmd_group_topic);
        }

        mqtt_ota_publish_status("online", "ready");
        break;
    }

    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "Disconnected from MQTT broker");
        xEventGroupClearBits(s_mqtt_event_group, MQTT_CONNECTED_BIT);
        break;

    case MQTT_EVENT_DATA:
        if (event->retain) {
            ESP_LOGW(TAG, "Ignoring retained MQTT command to prevent replay loops");
            break;
        }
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
        if (event->error_handle != NULL) {
            ESP_LOGE(TAG, "MQTT_EVENT_ERROR (type=%d, tls_err=0x%x, sock_errno=%d)",
                     event->error_handle->error_type,
                     (unsigned int)event->error_handle->esp_tls_last_esp_err,
                     event->error_handle->esp_transport_sock_errno);
        } else {
            ESP_LOGE(TAG, "MQTT_EVENT_ERROR");
        }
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

    if (s_mqtt_event_group == NULL) {
        s_mqtt_event_group = xEventGroupCreate();
        if (s_mqtt_event_group == NULL) {
            return ESP_ERR_NO_MEM;
        }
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
#ifdef CONFIG_OTA_HTTPS_SKIP_CERT_COMMON_NAME_CHECK
        mqtt_cfg.broker.verification.skip_cert_common_name_check = true;
#endif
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

bool mqtt_ota_is_started(void)
{
    return s_client != NULL;
}

bool mqtt_ota_is_connected(void)
{
    if (s_mqtt_event_group == NULL) {
        return false;
    }
    return (xEventGroupGetBits(s_mqtt_event_group) & MQTT_CONNECTED_BIT) != 0;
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
