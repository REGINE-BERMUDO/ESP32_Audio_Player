#include "esp_log.h"
#include "mp3_player.h"
#include "oled_display.h"
#include "player_buttons.h"
#include "player_ui.h"
#include "wifi_connection.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#include "wifi_credentials.example.h"
#endif

#define DEMO_URL "https://xavieryyyyyy.github.io/pocket-player-demo/" \
                 "Bruno%20Mars%20-%20Risk%20It%20All%20%5BOfficial%20Music%20Video%5D.mp3"
#define DEMO_TITLE "Risk It All"
#define DEMO_AUDIO_OFFSET 1641184
#define DEMO_ETAG "\"6b038549-79c1a0\""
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
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Audio setup failed: %s", esp_err_to_name(err));
        return;
    }
    mp3_player_set_volume(STARTUP_VOLUME);
    err = player_buttons_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Buttons unavailable: %s", esp_err_to_name(err));
    }

    err = oled_display_init();
    if (err == ESP_OK) {
        err = player_ui_start(DEMO_TITLE);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "OLED unavailable: %s", esp_err_to_name(err));
    }

    err = mp3_player_start_url_at(DEMO_URL, DEMO_AUDIO_OFFSET, DEMO_ETAG);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cloud playback could not start: %s", esp_err_to_name(err));
    }
}
