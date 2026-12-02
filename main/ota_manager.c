#include "ota_manager.h"

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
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

static const char *TAG = "OTA_MANAGER";

typedef struct {
    char url[OTA_URL_MAX_LEN];
    char expected_version[OTA_VER_MAX_LEN];
    bool force;
} ota_request_t;

static volatile bool s_ota_in_progress = false;
static volatile bool s_abort_requested = false;
static volatile bool s_ota_locked = false;
static ota_status_cb_t s_status_cb = NULL;

static void notify_status(const char *state, const char *detail)
{
    if (s_status_cb != NULL) {
        s_status_cb(state, detail != NULL ? detail : "");
    }
}

static esp_err_t ota_http_client_init_cb(esp_http_client_handle_t http_client)
{
    esp_http_client_set_header(http_client, "X-Device-Id", device_identity_get_id());
    esp_http_client_set_header(http_client, "X-Device-MAC", device_identity_get_mac_str());
    esp_http_client_set_header(http_client, "X-Device-Group", device_identity_get_group());
    esp_http_client_set_header(http_client, "X-Current-Version", device_identity_get_app_version());
    esp_http_client_set_header(http_client, "X-Running-Partition", device_identity_get_partition_label());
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

static void advanced_ota_task(void *pvParameter)
{
    ota_request_t *req = (ota_request_t *)pvParameter;
    esp_https_ota_handle_t https_ota_handle = NULL;
    esp_err_t err = ESP_FAIL;

    ESP_LOGI(TAG, "Starting OTA for device %s from %s",
             device_identity_get_id(), req->url);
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
    while (!s_abort_requested) {
        err = esp_https_ota_perform(https_ota_handle);
        if (err != ESP_ERR_HTTPS_OTA_IN_PROGRESS) {
            break;
        }
        ESP_LOGD(TAG, "Image bytes read: %d", esp_https_ota_get_image_len_read(https_ota_handle));
    }

    if (s_abort_requested) {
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
        free(req);
        s_ota_in_progress = false;
        esp_restart();
    } else {
        ESP_LOGE(TAG, "esp_https_ota_finish failed: %s", esp_err_to_name(err));
        notify_status("failed", esp_err_to_name(err));
    }

cleanup:
    free(req);
    s_ota_in_progress = false;
    vTaskDelete(NULL);
}

void ota_manager_set_status_callback(ota_status_cb_t cb)
{
    s_status_cb = cb;
}

bool ota_manager_is_in_progress(void)
{
    return s_ota_in_progress;
}

void ota_manager_request_abort(bool lock_updates)
{
    s_abort_requested = true;
    if (lock_updates) {
        s_ota_locked = true;
    }
}

esp_err_t ota_manager_start_update(const char *url, const char *expected_version, bool force)
{
    if (s_ota_locked) {
        ESP_LOGW(TAG, "OTA updates are locked due to active emergency state");
        return ESP_ERR_INVALID_STATE;
    }

    if (url == NULL || url[0] == '\0' || strlen(url) >= OTA_URL_MAX_LEN) {
        ESP_LOGE(TAG, "Invalid OTA URL");
        return ESP_ERR_INVALID_ARG;
    }

    if (s_ota_in_progress) {
        ESP_LOGW(TAG, "OTA update already in progress; ignoring request");
        return ESP_ERR_INVALID_STATE;
    }

    ota_request_t *req = calloc(1, sizeof(ota_request_t));
    if (req == NULL) {
        return ESP_ERR_NO_MEM;
    }

    strncpy(req->url, url, sizeof(req->url) - 1);
    if (expected_version != NULL) {
        strncpy(req->expected_version, expected_version, sizeof(req->expected_version) - 1);
    }
    req->force = force;

    s_abort_requested = false;
    s_ota_in_progress = true;
    BaseType_t status = xTaskCreate(
        advanced_ota_task,
        "advanced_ota_task",
        OTA_TASK_STACK_SIZE,
        req,
        OTA_TASK_PRIORITY,
        NULL
    );

    if (status != pdPASS) {
        s_ota_in_progress = false;
        free(req);
        ESP_LOGE(TAG, "Failed to create advanced_ota_task");
        return ESP_FAIL;
    }

    return ESP_OK;
}
