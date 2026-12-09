#ifndef OTA_MANAGER_H
#define OTA_MANAGER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Callback invoked to report OTA progress or terminal states (e.g., to MQTT).
 */
typedef void (*ota_status_cb_t)(const char *state, const char *detail);

/**
 * @brief Registers an optional status callback for OTA lifecycle events.
 */
void ota_manager_set_status_callback(ota_status_cb_t cb);

/**
 * @brief Returns true while an OTA update task is actively running.
 */
bool ota_manager_is_in_progress(void);

/**
 * @brief Requests an immediate abort of any running OTA download/flash operation.
 *
 * @param lock_updates If true, blocks subsequent OTA updates until next reboot.
 */
void ota_manager_request_abort(bool lock_updates);

/**
 * @brief Waits until any active OTA task finishes cleaning up (or times out).
 *
 * @param timeout_ms Maximum wait time in milliseconds.
 * @return true if no OTA task is running, false if timeout elapsed while still busy.
 */
bool ota_manager_wait_idle(uint32_t timeout_ms);

/**
 * @brief Launches an asynchronous FreeRTOS task to download, verify, and flash
 *        firmware from the given HTTPS/HTTP URL.
 *
 * @param url              Firmware binary URL.
 * @param expected_version Optional expected version string from command payload (may be NULL or "").
 * @param force            If true, flashes even when running version matches the downloaded image.
 * @return ESP_OK if the task was scheduled, ESP_ERR_INVALID_STATE if busy/locked,
 *         or ESP_ERR_INVALID_ARG / ESP_ERR_NO_MEM on invalid input or allocation failure.
 */
esp_err_t ota_manager_start_update(const char *url, const char *expected_version, bool force);

#ifdef __cplusplus
}
#endif

#endif // OTA_MANAGER_H
