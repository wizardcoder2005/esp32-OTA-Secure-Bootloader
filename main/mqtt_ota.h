#ifndef MQTT_OTA_H
#define MQTT_OTA_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initializes and starts the MQTT client for device-targeted OTA commands
 *        and status reporting. Idempotent; safe to call once network is up.
 *
 * @return ESP_OK on success, or an ESP-IDF error code.
 */
esp_err_t mqtt_ota_start(void);

/**
 * @brief Returns true if mqtt_ota_start() has already initialized the client.
 */
bool mqtt_ota_is_started(void);

/**
 * @brief Returns true if the MQTT client is currently connected to the broker.
 */
bool mqtt_ota_is_connected(void);

/**
 * @brief Waits until the MQTT client connects to the broker (or times out).
 *
 * @param timeout_ms Maximum wait duration in milliseconds.
 * @return true if connected within timeout, false otherwise.
 */
bool mqtt_ota_wait_connected(uint32_t timeout_ms);

/**
 * @brief Publishes a JSON status update to ota/device/<device_id>/status.
 */
void mqtt_ota_publish_status(const char *state, const char *detail);

#ifdef __cplusplus
}
#endif

#endif // MQTT_OTA_H
