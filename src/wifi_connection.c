#include "wifi_connection.h"

#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"

#define WIFI_READY BIT0
#define WIFI_FAILED BIT1
#define WIFI_RETRY_LIMIT 3

static const char *TAG = "WifiConnection";
static StaticEventGroup_t s_event_storage;
static EventGroupHandle_t s_events;
static unsigned s_retries;

static void on_network_event(void *arg, esp_event_base_t base,
                             int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (esp_wifi_connect() != ESP_OK) {
            xEventGroupSetBits(s_events, WIFI_FAILED);
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        xEventGroupClearBits(s_events, WIFI_READY);
        ESP_LOGW(TAG, "Disconnected (reason %u)", (unsigned)event->reason);
        if (s_retries < WIFI_RETRY_LIMIT) {
            s_retries++;
            if (esp_wifi_connect() == ESP_OK) {
                return;
            }
        }
        xEventGroupSetBits(s_events, WIFI_FAILED);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_retries = 0;
        xEventGroupSetBits(s_events, WIFI_READY);
    }
}

esp_err_t wifi_connection_connect(const char *ssid, const char *password)
{
    wifi_config_t station = {0};
    ESP_RETURN_ON_FALSE(ssid && ssid[0] && password, ESP_ERR_INVALID_ARG, TAG,
                        "Set your network in include/wifi_credentials.h");
    size_t ssid_len = strlen(ssid);
    size_t password_len = strlen(password);
    ESP_RETURN_ON_FALSE(ssid_len > 0 && ssid_len <= sizeof(station.sta.ssid)
                        && password_len < sizeof(station.sta.password),
                        ESP_ERR_INVALID_ARG, TAG, "Invalid credential length");
    memcpy(station.sta.ssid, ssid, ssid_len);
    memcpy(station.sta.password, password, password_len);
    station.sta.threshold.authmode = password_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    ESP_RETURN_ON_FALSE(!s_events, ESP_ERR_INVALID_STATE, TAG, "Already initialized");
    ESP_RETURN_ON_ERROR(nvs_flash_init(), TAG, "Initialize NVS");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Initialize network stack");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "Create event loop");
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&config), TAG, "Initialize Wi-Fi driver");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "Set Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Set station mode");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &station), TAG, "Set station credentials");

    s_events = xEventGroupCreateStatic(&s_event_storage);
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  on_network_event, NULL),
                        TAG, "Register Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  on_network_event, NULL),
                        TAG, "Register IP event");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Start Wi-Fi");

    ESP_LOGI(TAG, "Waiting for a Wi-Fi IP address");
    EventBits_t bits = xEventGroupWaitBits(s_events, WIFI_READY | WIFI_FAILED,
                                          pdFALSE, pdFALSE, pdMS_TO_TICKS(20000));
    if (bits & WIFI_READY) {
        ESP_LOGI(TAG, "Wi-Fi connected");
        return ESP_OK;
    }
    return (bits & WIFI_FAILED) ? ESP_FAIL : ESP_ERR_TIMEOUT;
}
