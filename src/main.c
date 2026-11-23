#include "cloud_playlist.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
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

#define STARTUP_VOLUME 20
#define WAIT_FOR_WIFI_MS 100

static const char *TAG = "Main";

static void play_track(size_t index)
{
    const cloud_track_t *track = cloud_playlist_track(index);
    player_ui_set_loading(true);
    esp_err_t err = mp3_player_start_url_at(track->url, track->audio_offset, track->etag);
    player_ui_set_loading(false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not play %s: %s", track->title, esp_err_to_name(err));
    }
}

static void run_playlist(bool controls_available)
{
    size_t selected = 0;
    bool pending_play = true;

    for (;;) {
        if (pending_play && wifi_connection_is_ready()) {
            pending_play = false;
            play_track(selected);
        }
        if (!controls_available) {
            if (!pending_play) {
                return;
            }
            vTaskDelay(pdMS_TO_TICKS(WAIT_FOR_WIFI_MS));
            continue;
        }
        player_track_action_t action;
        if (!player_buttons_wait_track_action(&action, pending_play ? WAIT_FOR_WIFI_MS : UINT32_MAX)) {
            continue;
        }
        if (action == PLAYER_TRACK_TOGGLE) {
            if (mp3_player_is_playing()) {
                bool paused = !mp3_player_is_paused();
                if (mp3_player_set_paused(paused) == ESP_OK) {
                    ESP_LOGI(TAG, "Playback %s", paused ? "paused" : "resumed");
                }
            } else {
                mp3_player_reset_info();
                pending_play = !pending_play;
            }
            continue;
        }

        pending_play = pending_play || (mp3_player_is_playing() && !mp3_player_is_paused());
        mp3_player_stop();
        while (mp3_player_is_playing()) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        mp3_player_reset_info();
        size_t count = cloud_playlist_count();
        selected = action == PLAYER_TRACK_NEXT ? (selected + 1) % count : (selected + count - 1) % count;
        player_ui_select_track(selected);
    }
}

void app_main(void)
{
    esp_err_t err = wifi_connection_start(POCKET_WIFI_SSID, POCKET_WIFI_PASSWORD);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi setup failed: %s", esp_err_to_name(err));
    }

    err = mp3_player_init(GPIO_NUM_27, GPIO_NUM_25, GPIO_NUM_26);  /* BCLK, WS, DOUT */
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Audio setup failed: %s", esp_err_to_name(err));
        return;
    }
    mp3_player_set_volume(STARTUP_VOLUME);
    err = player_buttons_start();
    bool controls_available = err == ESP_OK;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Buttons unavailable: %s", esp_err_to_name(err));
    }

    err = oled_display_init();
    if (err == ESP_OK) {
        err = player_ui_start();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "OLED unavailable: %s", esp_err_to_name(err));
    }

    run_playlist(controls_available);
}
