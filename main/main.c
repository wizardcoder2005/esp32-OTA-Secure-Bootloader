#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "esp_eth.h"
#include "esp_eth_mac_openeth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "ota_manager.h"

static const char *TAG = "MAIN";

#if CONFIG_ETH_USE_OPENETH
#define ETH_GOT_IP_BIT BIT0
static EventGroupHandle_t s_net_event_group;
static esp_eth_handle_t s_eth_handle = NULL;

static void stop_qemu_ethernet(void)
{
    if (s_eth_handle != NULL) {
        esp_eth_stop(s_eth_handle);
    }
}

static void on_got_ip(void *arg, esp_event_base_t event_base,
                      int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_base;
    (void)event_id;
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "Ethernet Got IP: " IPSTR " (GW: " IPSTR ")",
             IP2STR(&event->ip_info.ip), IP2STR(&event->ip_info.gw));
    xEventGroupSetBits(s_net_event_group, ETH_GOT_IP_BIT);
}

static void init_qemu_ethernet(void)
{
    s_net_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *eth_netif = esp_netif_new(&cfg);

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.reset_gpio_num = -1;

    esp_eth_mac_t *mac = esp_eth_mac_new_openeth(&mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_config);

    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&eth_config, &s_eth_handle));
    ESP_ERROR_CHECK(esp_netif_attach(eth_netif, esp_eth_new_netif_glue(s_eth_handle)));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &on_got_ip, NULL));
    ESP_ERROR_CHECK(esp_register_shutdown_handler(stop_qemu_ethernet));
    ESP_ERROR_CHECK(esp_eth_start(s_eth_handle));

    ESP_LOGI(TAG, "Waiting for QEMU OpenCores Ethernet DHCP lease...");
    xEventGroupWaitBits(s_net_event_group, ETH_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(10000));
}
#endif

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition truncated or version mismatch; erasing and re-initializing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    const esp_partition_t *running = esp_ota_get_running_partition();
    printf("Running Base Firmware Version 1.0.0\n");
    ESP_LOGI(TAG, "Active running partition: %s (offset 0x%08lx)",
             running->label, (unsigned long)running->address);

#if CONFIG_ETH_USE_OPENETH
    init_qemu_ethernet();
#else
    ESP_LOGI(TAG, "Simulating network initialization delay (10 seconds)...");
    vTaskDelay(pdMS_TO_TICKS(10000));
#endif

    if (running->subtype == ESP_PARTITION_SUBTYPE_APP_FACTORY) {
        ESP_LOGI(TAG, "Booted from factory partition; starting OTA update...");
        start_ota_update_task();
    } else {
        ESP_LOGI(TAG, "Successfully booted from OTA partition '%s'! OTA pipeline verification complete.",
                 running->label);
    }
}
