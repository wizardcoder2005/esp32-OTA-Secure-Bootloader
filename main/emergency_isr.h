#ifndef EMERGENCY_ISR_H
#define EMERGENCY_ISR_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Installs the GPIO interrupt service and starts the high-priority
 *        FreeRTOS emergency breakdown recovery task.
 *
 * @return ESP_OK on success, or an ESP-IDF error code.
 */
esp_err_t emergency_isr_init(void);

/**
 * @brief Returns true once an emergency breakdown interrupt has been latched.
 */
bool emergency_isr_is_triggered(void);

#ifdef __cplusplus
}
#endif

#endif // EMERGENCY_ISR_H
