#include "ota_manager.h"

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_https_ota.h"
#include "esp_log.h"
#include "esp_system.h"
#include "device_identity.h"

#define OTA_TASK_STACK_SIZE 10240
#define OTA_TASK_PRIORITY   5
#define OTA_URL_MAX_LEN     512
#define OTA_VER_MAX_LEN     32
#define OTA_IDLE_BIT        BIT0

static const char *TAG = "OTA_MANAGER";

typedef struct {
    char url[OTA_URL_MAX_LEN];
    char expected_version[OTA_VER_MAX_LEN];
    bool force;
} ota_request_t;

static portMUX_TYPE s_ota_lock = portMUX_INITIALIZER_UNLOCKED;
static EventGroupHandle_t s_ota_event_group = NULL;
static bool s_ota_in_progress = false;
static bool s_abort_requested = false;
static bool s_ota_locked = false;
static ota_status_cb_t s_status_cb = NULL;

static void ensure_event_group(void)
{
    if (s_ota_event_group == NULL) {
        EventGroupHandle_t eg = xEventGroupCreate();
        if (eg != NULL) {
            taskENTER_CRITICAL(&s_ota_lock);
            if (s_ota_event_group == NULL) {
                s_ota_event_group = eg;
                if (!s_ota_in_progress) {
                    xEventGroupSetBits(s_ota_event_group, OTA_IDLE_BIT);
                }
                eg = NULL;
            }
            taskEXIT_CRITICAL(&s_ota_lock);
            if (eg != NULL) {
                vEventGroupDelete(eg);
            }
        }
    }
}

static bool is_abort_requested(void)
{
    taskENTER_CRITICAL(&s_ota_lock);
    bool abort_flag = s_abort_requested;
    taskEXIT_CRITICAL(&s_ota_lock);
    return abort_flag;
}

static void notify_status(const char *state, const char *detail)
{
    ota_status_cb_t cb = s_status_cb;
    if (cb != NULL) {
        cb(state, detail != NULL ? detail : "");
    }
}

static esp_err_t ota_http_client_init_cb(esp_http_client_handle_t http_client)
{
    const struct {
        const char *key;
        const char *val;
    } headers[] = {
        { "X-Device-Id", device_identity_get_id() },
        { "X-Device-MAC", device_identity_get_mac_str() },
        { "X-Device-Group", device_identity_get_group() },
        { "X-Current-Version", device_identity_get_app_version() },
        { "X-Running-Partition", device_identity_get_partition_label() },
    };

    for (size_t i = 0; i < sizeof(headers) / sizeof(headers[0]); i++) {
        esp_err_t err = esp_http_client_set_header(http_client, headers[i].key, headers[i].val);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set HTTP header '%s': %s",
                     headers[i].key, esp_err_to_name(err));
            return err;
        }
    }
    return ESP_OK;
}

static esp_err_t validate_image_header(const esp_app_desc_t *new_app_info,
                                       const ota_request_t *req)
{
    if (new_app_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "Server image -> project: %s, version: %s, compiled: %s %s",
             new_app_info->project_name, new_app_info->version,
             new_app_info->date, new_app_info->time);

    const char *running_project = device_identity_get_project_name();
    if (strcmp(new_app_info->project_name, running_project) != 0) {
        ESP_LOGE(TAG, "Project mismatch: image '%s' != device '%s'",
                 new_app_info->project_name, running_project);
        notify_status("failed", "project_name_mismatch");
        return ESP_ERR_INVALID_VERSION;
    }

    if (!req->force && req->expected_version[0] != '\0' &&
        strcmp(new_app_info->version, req->expected_version) != 0) {
        ESP_LOGE(TAG, "Version mismatch: image '%s' != expected '%s'",
                 new_app_info->version, req->expected_version);
        notify_status("failed", "expected_version_mismatch");
        return ESP_ERR_INVALID_VERSION;
    }

    const char *running_ver = device_identity_get_app_version();
    if (!req->force && strcmp(new_app_info->version, running_ver) == 0) {
        ESP_LOGI(TAG, "Device is already running version %s; skipping flash", running_ver);
        notify_status("up_to_date", running_ver);
        return ESP_ERR_INVALID_STATE;
    }

    return ESP_OK;
}

static void finish_ota_task_state(ota_request_t *req)
{
    free(req);
    taskENTER_CRITICAL(&s_ota_lock);
    s_ota_in_progress = false;
    taskEXIT_CRITICAL(&s_ota_lock);
    if (s_ota_event_group != NULL) {
        xEventGroupSetBits(s_ota_event_group, OTA_IDLE_BIT);
    }
}

static void advanced_ota_task(void *pvParameter)
{
    ota_request_t *req = (ota_request_t *)pvParameter;
    esp_https_ota_handle_t https_ota_handle = NULL;
    esp_err_t err = ESP_FAIL;

    ESP_LOGI(TAG, "Starting OTA for device %s from %s",
             device_identity_get_id(), req->url);
    if (strncmp(req->url, "http://", 7) == 0) {
        ESP_LOGW(TAG, "Using unencrypted HTTP OTA URL (not recommended for production)");
    }
    notify_status("checking", req->url);

    esp_http_client_config_t http_config = {
        .url = req->url,
        .timeout_ms = 15000,
        .keep_alive_enable = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
#ifdef CONFIG_OTA_HTTPS_SKIP_CERT_COMMON_NAME_CHECK
        .skip_cert_common_name_check = true,
#endif
    };

    esp_https_ota_config_t ota_config = {
        .http_config = &http_config,
        .http_client_init_cb = ota_http_client_init_cb,
    };

    err = esp_https_ota_begin(&ota_config, &https_ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_https_ota_begin failed: %s", esp_err_to_name(err));
        notify_status("failed", esp_err_to_name(err));
        goto cleanup;
    }

    esp_app_desc_t new_app_info;
    err = esp_https_ota_get_img_desc(https_ota_handle, &new_app_info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_https_ota_get_img_desc failed: %s", esp_err_to_name(err));
        notify_status("failed", esp_err_to_name(err));
        esp_https_ota_abort(https_ota_handle);
        goto cleanup;
    }

    err = validate_image_header(&new_app_info, req);
    if (err != ESP_OK) {
        esp_https_ota_abort(https_ota_handle);
        goto cleanup;
    }

    notify_status("downloading", new_app_info.version);
    int last_logged_kb = -64;
    while (!is_abort_requested()) {
        err = esp_https_ota_perform(https_ota_handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        int read_kb = esp_https_ota_get_image_len_read(https_ota_handle) / 1024;
        if (read_kb - last_logged_kb >= 64) {
            ESP_LOGI(TAG, "Downloading firmware: %d KB", read_kb);
            last_logged_kb = read_kb;
        }
    }

    if (is_abort_requested()) {
        ESP_LOGW(TAG, "OTA update aborted by emergency request");
        notify_status("aborted", "emergency_breakdown");
        esp_https_ota_abort(https_ota_handle);
        goto cleanup;
    }

    if (err != ESP_OK || !esp_https_ota_is_complete_data_received(https_ota_handle)) {
        ESP_LOGE(TAG, "OTA stream failed (err=%s)", esp_err_to_name(err));
        notify_status("failed", "incomplete_or_stream_error");
        esp_https_ota_abort(https_ota_handle);
        goto cleanup;
    }

    err = esp_https_ota_finish(https_ota_handle);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "OTA update to v%s succeeded. Rebooting...", new_app_info.version);
        notify_status("rebooting", new_app_info.version);
        vTaskDelay(pdMS_TO_TICKS(500));
        finish_ota_task_state(req);
        esp_restart();
    } else {
        ESP_LOGE(TAG, "esp_https_ota_finish failed: %s", esp_err_to_name(err));
        notify_status("failed", esp_err_to_name(err));
    }

cleanup:
    finish_ota_task_state(req);
    vTaskDelete(NULL);
}

void ota_manager_set_status_callback(ota_status_cb_t cb)
{
    s_status_cb = cb;
}

bool ota_manager_is_in_progress(void)
{
    taskENTER_CRITICAL(&s_ota_lock);
    bool busy = s_ota_in_progress;
    taskEXIT_CRITICAL(&s_ota_lock);
    return busy;
}

void ota_manager_request_abort(bool lock_updates)
{
    taskENTER_CRITICAL(&s_ota_lock);
    s_abort_requested = true;
    if (lock_updates) {
        s_ota_locked = true;
    }
    taskEXIT_CRITICAL(&s_ota_lock);
}

bool ota_manager_wait_idle(uint32_t timeout_ms)
{
    ensure_event_group();
    if (!ota_manager_is_in_progress()) {
        return true;
    }
    if (s_ota_event_group == NULL) {
        return false;
    }
    EventBits_t bits = xEventGroupWaitBits(s_ota_event_group,
                                           OTA_IDLE_BIT,
                                           pdFALSE,
                                           pdTRUE,
                                           pdMS_TO_TICKS(timeout_ms));
    return (bits & OTA_IDLE_BIT) != 0;
}

esp_err_t ota_manager_start_update(const char *url, const char *expected_version, bool force)
{
    ensure_event_group();

    if (url == NULL || url[0] == '\0' || strlen(url) >= OTA_URL_MAX_LEN) {
        ESP_LOGE(TAG, "Invalid OTA URL");
        return ESP_ERR_INVALID_ARG;
    }

    bool is_https = (strncmp(url, "https://", 8) == 0);
    bool is_http = (strncmp(url, "http://", 7) == 0);
    if (!is_https && !is_http) {
        ESP_LOGE(TAG, "Unsupported URL scheme (must be https:// or http://)");
        return ESP_ERR_INVALID_ARG;
    }
#ifndef CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP
    if (is_http) {
        ESP_LOGE(TAG, "Plain HTTP OTA rejected (CONFIG_ESP_HTTPS_OTA_ALLOW_HTTP=n)");
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif

    taskENTER_CRITICAL(&s_ota_lock);
    if (s_ota_locked) {
        taskEXIT_CRITICAL(&s_ota_lock);
        ESP_LOGW(TAG, "OTA updates are locked due to active emergency state");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ota_in_progress) {
        taskEXIT_CRITICAL(&s_ota_lock);
        ESP_LOGW(TAG, "OTA update already in progress; ignoring request");
        return ESP_ERR_INVALID_STATE;
    }
    s_abort_requested = false;
    s_ota_in_progress = true;
    taskEXIT_CRITICAL(&s_ota_lock);

    if (s_ota_event_group != NULL) {
        xEventGroupClearBits(s_ota_event_group, OTA_IDLE_BIT);
    }

    ota_request_t *req = calloc(1, sizeof(ota_request_t));
    if (req == NULL) {
        finish_ota_task_state(NULL);
        return ESP_ERR_NO_MEM;
    }

    strncpy(req->url, url, sizeof(req->url) - 1);
    if (expected_version != NULL) {
        strncpy(req->expected_version, expected_version, sizeof(req->expected_version) - 1);
    }
    req->force = force;

    BaseType_t status = xTaskCreate(
        advanced_ota_task,
        "advanced_ota_task",
        OTA_TASK_STACK_SIZE,
        req,
        OTA_TASK_PRIORITY,
        NULL
    );

    if (status != pdPASS) {
        ESP_LOGE(TAG, "Failed to create advanced_ota_task");
        finish_ota_task_state(req);
        return ESP_FAIL;
    }

    return ESP_OK;
}
