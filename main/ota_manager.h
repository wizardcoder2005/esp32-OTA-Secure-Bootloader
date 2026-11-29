#ifndef OTA_MANAGER_H
#define OTA_MANAGER_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Spawns the FreeRTOS task responsible for performing an OTA firmware update.
 */
void start_ota_update_task(void);

#ifdef __cplusplus
}
#endif

#endif // OTA_MANAGER_H
