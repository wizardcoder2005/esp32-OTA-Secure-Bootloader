#ifndef DEVICE_IDENTITY_H
#define DEVICE_IDENTITY_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initializes device identity metadata from eFuse MAC, app descriptor,
 *        and the active OTA partition.
 *
 * @return ESP_OK on success, or an ESP-IDF error code if MAC lookup fails.
 */
esp_err_t device_identity_init(void);

/**
 * @brief Returns the 12-character uppercase hex device ID (e.g., "246F28ABCDEF").
 */
const char *device_identity_get_id(void);

/**
 * @brief Returns the colon-separated MAC string (e.g., "24:6F:28:AB:CD:EF").
 */
const char *device_identity_get_mac_str(void);

/**
 * @brief Returns the configured logical device group (CONFIG_OTA_DEVICE_GROUP).
 */
const char *device_identity_get_group(void);

/**
 * @brief Returns the running firmware's version string from esp_app_desc_t.
 */
const char *device_identity_get_app_version(void);

/**
 * @brief Returns the running firmware's project name from esp_app_desc_t.
 */
const char *device_identity_get_project_name(void);

/**
 * @brief Returns the label of the currently executing flash partition.
 */
const char *device_identity_get_partition_label(void);

#ifdef __cplusplus
}
#endif

#endif // DEVICE_IDENTITY_H
