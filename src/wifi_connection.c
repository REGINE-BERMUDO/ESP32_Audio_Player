#include "wifi_connection.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_check.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs_flash.h"

#define WIFI_READY BIT0
#define RETRY_BASE_US 250000ULL
#define RETRY_MAX_SHIFT 5

static const char *TAG = "WifiConnection";
static StaticEventGroup_t s_event_storage;
static EventGroupHandle_t s_events;
static atomic_uint s_retries;
static esp_timer_handle_t s_reconnect_timer;

bool wifi_connection_is_ready(void)
{
    return s_events && (xEventGroupGetBits(s_events) & WIFI_READY);
}

static void schedule_reconnect(void)
{
    unsigned attempt = atomic_fetch_add(&s_retries, 1);
    unsigned shift = attempt < RETRY_MAX_SHIFT ? attempt : RETRY_MAX_SHIFT;
    esp_err_t err = esp_timer_start_once(s_reconnect_timer, RETRY_BASE_US << shift);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "Could not schedule reconnect: %s", esp_err_to_name(err));
    }
}

static void try_connect(void *arg)
{
    (void)arg;
    if (!wifi_connection_is_ready() && esp_wifi_connect() != ESP_OK) {
        schedule_reconnect();
    }
}

static void on_network_event(void *arg, esp_event_base_t base,
                             int32_t id, void *data)
{
    (void)arg;

    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        try_connect(NULL);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *event = data;
        xEventGroupClearBits(s_events, WIFI_READY);
        ESP_LOGW(TAG, "Disconnected (reason %u)", (unsigned)event->reason);
        schedule_reconnect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(s_events, WIFI_READY);
        s_retries = 0;
        esp_timer_stop(s_reconnect_timer);
        ESP_LOGI(TAG, "Wi-Fi connected");
    }
}

esp_err_t wifi_connection_start(const char *ssid, const char *password)
{
    wifi_config_t station = {0};
    ESP_RETURN_ON_FALSE(ssid && ssid[0] && password, ESP_ERR_INVALID_ARG, TAG,
                        "Set your network in include/wifi_credentials.h");
    size_t ssid_len = strlen(ssid);
    size_t password_len = strlen(password);
    bool valid_password = password_len == 0 || (password_len >= 8 && password_len < 64) ||
                          (password_len == 64 && strspn(password, "0123456789abcdefABCDEF") == 64);
    ESP_RETURN_ON_FALSE(ssid_len > 0 && ssid_len <= sizeof(station.sta.ssid)
                        && valid_password,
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
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not disable Wi-Fi modem sleep: %s", esp_err_to_name(err));
    }

    s_events = xEventGroupCreateStatic(&s_event_storage);
    const esp_timer_create_args_t timer = {
        .callback = try_connect,
        .name = "wifi_retry",
    };
    ESP_RETURN_ON_ERROR(esp_timer_create(&timer, &s_reconnect_timer), TAG, "Create reconnect timer");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                  on_network_event, NULL),
                        TAG, "Register Wi-Fi events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                  on_network_event, NULL),
                        TAG, "Register IP event");
    return esp_wifi_start();
}
