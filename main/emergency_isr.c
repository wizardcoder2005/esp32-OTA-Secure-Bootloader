#include "emergency_isr.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"

#include "mqtt_ota.h"
#include "ota_manager.h"

#define EMERGENCY_TASK_STACK_SIZE 4096
#define EMERGENCY_TASK_PRIORITY   10

static const char *TAG = "EMERGENCY_ISR";

static TaskHandle_t s_emergency_task_handle = NULL;
static volatile bool s_emergency_triggered = false;

#if (CONFIG_OTA_EMERGENCY_GPIO >= 0) && (CONFIG_OTA_EMERGENCY_OUTPUT_GPIO == CONFIG_OTA_EMERGENCY_GPIO)
#error "CONFIG_OTA_EMERGENCY_OUTPUT_GPIO cannot be the same pin as CONFIG_OTA_EMERGENCY_GPIO"
#endif

#if CONFIG_OTA_EMERGENCY_GPIO >= 0

static void IRAM_ATTR emergency_gpio_isr_handler(void *arg)
{
    (void)arg;
    BaseType_t higher_priority_task_woken = pdFALSE;
    if (s_emergency_task_handle != NULL) {
        vTaskNotifyGiveFromISR(s_emergency_task_handle, &higher_priority_task_woken);
        portYIELD_FROM_ISR(higher_priority_task_woken);
    }
}

static void emergency_recovery_task(void *pvParameter)
{
    (void)pvParameter;

    while (1) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        /* Debounce / hold-time filter in task context */
        vTaskDelay(pdMS_TO_TICKS(CONFIG_OTA_EMERGENCY_DEBOUNCE_MS));
        if (gpio_get_level((gpio_num_t)CONFIG_OTA_EMERGENCY_GPIO) != 0) {
            ulTaskNotifyTake(pdTRUE, 0);
            continue;
        }

        __atomic_store_n(&s_emergency_triggered, true, __ATOMIC_RELEASE);
        gpio_intr_disable((gpio_num_t)CONFIG_OTA_EMERGENCY_GPIO);

#if CONFIG_OTA_EMERGENCY_OUTPUT_GPIO >= 0
        gpio_set_level((gpio_num_t)CONFIG_OTA_EMERGENCY_OUTPUT_GPIO, 1);
#endif

        ESP_LOGE(TAG, "EMERGENCY BREAKDOWN DETECTED on GPIO %d! Entering safe state.",
                 CONFIG_OTA_EMERGENCY_GPIO);

        ota_manager_request_abort(true);
        if (!ota_manager_wait_idle(3000)) {
            ESP_LOGW(TAG, "OTA task did not stop within 3s; proceeding with emergency recovery");
        }

        const esp_partition_t *running = esp_ota_get_running_partition();

#ifdef CONFIG_OTA_EMERGENCY_REVERT_TO_FACTORY
        if (running != NULL && running->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY) {
            const esp_partition_t *factory = esp_partition_find_first(
                ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
            if (factory != NULL) {
                mqtt_ota_publish_status("emergency_breakdown", "reverting_to_factory");
                vTaskDelay(pdMS_TO_TICKS(300));

                esp_err_t err = esp_ota_set_boot_partition(factory);
                if (err == ESP_OK) {
                    ESP_LOGW(TAG, "Boot partition reverted to 'factory'; rebooting...");
                    esp_restart();
                }
                ESP_LOGE(TAG, "Failed to set factory boot partition: %s", esp_err_to_name(err));
            } else {
                ESP_LOGE(TAG, "Factory partition not found; remaining in locked safe mode");
            }
        }
#endif

        mqtt_ota_publish_status("emergency_safe_mode",
                                running != NULL ? running->label : "unknown");
        ESP_LOGW(TAG, "Emergency latched in safe mode (OTA updates locked until reset).");
        vTaskDelete(NULL);
    }
}

#endif /* CONFIG_OTA_EMERGENCY_GPIO >= 0 */

esp_err_t emergency_isr_init(void)
{
#if CONFIG_OTA_EMERGENCY_GPIO < 0
    ESP_LOGI(TAG, "Emergency breakdown GPIO ISR disabled (CONFIG_OTA_EMERGENCY_GPIO=-1)");
    return ESP_OK;
#else
#if CONFIG_OTA_EMERGENCY_GPIO == 0
    ESP_LOGW(TAG, "Emergency ISR armed on GPIO 0 (boot strapping pin: use momentary trigger only)");
#endif

#if CONFIG_OTA_EMERGENCY_OUTPUT_GPIO >= 0
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_OTA_EMERGENCY_OUTPUT_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&out_cfg));
    gpio_set_level((gpio_num_t)CONFIG_OTA_EMERGENCY_OUTPUT_GPIO, 0);
#endif

    BaseType_t task_ok = xTaskCreate(
        emergency_recovery_task,
        "emergency_task",
        EMERGENCY_TASK_STACK_SIZE,
        NULL,
        EMERGENCY_TASK_PRIORITY,
        &s_emergency_task_handle
    );
    if (task_ok != pdPASS) {
        ESP_LOGE(TAG, "Failed to create emergency_task");
        return ESP_FAIL;
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << CONFIG_OTA_EMERGENCY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));

    esp_err_t err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio_install_isr_service failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(gpio_isr_handler_add((gpio_num_t)CONFIG_OTA_EMERGENCY_GPIO,
                                         emergency_gpio_isr_handler,
                                         NULL));

    ESP_LOGI(TAG, "Emergency breakdown ISR armed on GPIO %d (debounce %d ms)",
             CONFIG_OTA_EMERGENCY_GPIO, CONFIG_OTA_EMERGENCY_DEBOUNCE_MS);
    return ESP_OK;
#endif
}

bool emergency_isr_is_triggered(void)
{
    return __atomic_load_n(&s_emergency_triggered, __ATOMIC_ACQUIRE);
}
