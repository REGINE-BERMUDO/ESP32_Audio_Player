#include "esp_log.h"
#include "mp3_player.h"
#include "wifi_connection.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#include "wifi_credentials.example.h"
#endif

#define DEMO_URL "https://xavieryyyyyy.github.io/pocket-player-demo/demo.mp3"
#define STARTUP_VOLUME 20

static const char *TAG = "Main";

void app_main(void)
{
    esp_err_t err = wifi_connection_connect(POCKET_WIFI_SSID, POCKET_WIFI_PASSWORD);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi connection failed: %s", esp_err_to_name(err));
        return;
    }

    err = mp3_player_init(GPIO_NUM_27, GPIO_NUM_25, GPIO_NUM_26);  /* BCLK, WS, DOUT */
    if (err == ESP_OK) {
        mp3_player_set_volume(STARTUP_VOLUME);
        err = mp3_player_start_url(DEMO_URL);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cloud playback could not start: %s", esp_err_to_name(err));
    }
}
