#include "cloud_playlist.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mp3_player.h"
#include "oled_display.h"
#include "player_buttons.h"
#include "player_pins.h"
#include "player_ui.h"
#include "wifi_connection.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#include "wifi_credentials.example.h"
#endif

#define STARTUP_VOLUME 20
#define PLAYLIST_POLL_MS 40
#define TRACK_SETTLE_MS 200

static const char *TAG = "Main";

static esp_err_t play_track(size_t index)
{
    const cloud_track_t *track = cloud_playlist_track(index);
    player_ui_set_loading(true);
    esp_err_t err = mp3_player_start_url_at(track->url, track->audio_offset, track->etag);
    player_ui_set_loading(false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not play %s: %s", track->title, esp_err_to_name(err));
    }
    return err;
}

static void run_playlist(bool controls_available)
{
    size_t selected = 0;
    const size_t count = cloud_playlist_count();
    bool pending_play = true;
    bool navigating = false;
    bool stopping = false;
    TickType_t last_skip = 0;

    if (count == 0) {
        return;
    }

    for (;;) {
        player_track_action_t action;
        bool pressed = controls_available &&
                       player_buttons_wait_track_action(&action, PLAYLIST_POLL_MS);
        if (!controls_available) {
            vTaskDelay(pdMS_TO_TICKS(PLAYLIST_POLL_MS));
        }

        bool playing = mp3_player_is_playing();
        bool completed = !playing && mp3_player_take_completion() && !stopping;
        stopping = stopping && playing;

        if (pressed && action == PLAYER_TRACK_TOGGLE) {
            if (playing && !stopping) {
                bool paused = !mp3_player_is_paused();
                if (mp3_player_set_paused(paused) == ESP_OK) {
                    ESP_LOGI(TAG, "Playback %s", paused ? "paused" : "resumed");
                }
            } else {
                pending_play = !pending_play && !completed;
                mp3_player_reset_info();
            }
            continue;
        }
        if (pressed) {
            if (playing && !stopping) {
                pending_play = pending_play || !mp3_player_is_paused();
                mp3_player_stop();
                stopping = true;
            }
            pending_play = pending_play || completed;
            selected = action == PLAYER_TRACK_NEXT ?
                       (selected + 1) % count : (selected + count - 1) % count;
            navigating = true;
            last_skip = xTaskGetTickCount();
            continue;
        }

        if (playing) {
            continue;
        }
        if (completed) {
            selected = (selected + 1) % count;
            pending_play = true;
            mp3_player_reset_info();
            player_ui_select_track(selected);
        }
        if (navigating) {
            /* Let a burst of skips settle before opening another HTTPS stream. */
            if (xTaskGetTickCount() - last_skip < pdMS_TO_TICKS(TRACK_SETTLE_MS)) {
                continue;
            }
            navigating = false;
            mp3_player_reset_info();
            player_ui_select_track(selected);
        }
        if (pending_play && wifi_connection_is_ready()) {
            esp_err_t err = play_track(selected);
            pending_play = err != ESP_OK && !wifi_connection_is_ready();
        }
    }
}

void app_main(void)
{
    esp_err_t err = wifi_connection_start(POCKET_WIFI_SSID, POCKET_WIFI_PASSWORD);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi setup failed: %s", esp_err_to_name(err));
    }

    err = mp3_player_init(PLAYER_BCLK, PLAYER_WS, PLAYER_DOUT);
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
