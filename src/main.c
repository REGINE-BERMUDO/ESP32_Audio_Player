#include "cloud_library.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mp3_player.h"
#include "oled_display.h"
#include "player_buttons.h"
#include "player_pins.h"
#include "player_sources.h"
#include "player_ui.h"
#include "usb_library.h"
#include "wifi_connection.h"

#if __has_include("wifi_credentials.h")
#include "wifi_credentials.h"
#else
#include "wifi_credentials.example.h"
#endif

#define STARTUP_VOLUME 20
#define PLAYLIST_POLL_MS 20
#define PLAYLIST_STACK_BYTES (6 * 1024)
#define CLOUD_TRACK_SETTLE_MS 100
#define USB_RESCAN_MS 500
#define CLOUD_RESCAN_MS 120000

static const char *TAG = "Main";

typedef struct {
    bool controls_available;
    uint32_t tracks;
} playlist_start_t;

static esp_err_t play_track(player_source_t source, size_t index)
{
    player_ui_set_loading(true);
    esp_err_t err = player_source_play(source, index);
    player_ui_set_loading(false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not play track %u: %s", (unsigned)index + 1, esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "Playlist stack minimum free: %u bytes",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    return err;
}

static void run_playlist(void *arg)
{
    const playlist_start_t *start = arg;
    const bool controls_available = start->controls_available;
    uint32_t tracks = start->tracks;
    player_source_t source = PLAYER_SOURCE_CLOUD;
    size_t selected = 0;
    bool pending_play = true;
    bool navigating = false;
    bool stopping = false;
    bool source_changed = false;
    TickType_t last_skip = 0;
    TickType_t last_scan = 0;
    TickType_t last_cloud_check = 0;
    bool checked_cloud = false;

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

        if (playing && !stopping && !source_changed && source == PLAYER_SOURCE_USB) {
            uint32_t latest = usb_library_cached_tracks();
            size_t index = player_source_track_index(tracks, selected);
            if (latest != tracks && index != SIZE_MAX && (latest & (UINT32_C(1) << index))) {
                tracks = latest;
                selected = __builtin_popcount(tracks & ((UINT32_C(1) << index) - 1));
                player_ui_select_source(source, tracks, selected);
            }
        }

        if (pressed && action == PLAYER_CHANGE_SOURCE) {
            if (playing && !stopping) {
                mp3_player_stop();
                stopping = true;
            }
            source = (source + 1) % PLAYER_SOURCE_COUNT;
            tracks = 0;
            selected = 0;
            pending_play = true;
            navigating = false;
            source_changed = true;
            player_ui_set_loading(true);
            player_ui_select_source(source, 0, 0);
            continue;
        }

        if (pressed && action == PLAYER_TRACK_TOGGLE) {
            if (source == PLAYER_SOURCE_BLUETOOTH) {
                continue;
            }
            if (playing && !stopping) {
                bool paused = !mp3_player_is_paused();
                if (mp3_player_set_paused(paused) == ESP_OK) {
                    ESP_LOGI(TAG, "Playback %s", paused ? "paused" : "resumed");
                }
            } else {
                pending_play = !pending_play && !completed;
                if (!pending_play) {
                    player_ui_set_loading(false);
                }
                mp3_player_reset_info();
            }
            continue;
        }
        if (pressed) {
            size_t count = (size_t)__builtin_popcount(tracks);
            if (!count) {
                continue;
            }
            if (playing && !stopping) {
                pending_play = pending_play || !mp3_player_is_paused();
                mp3_player_stop();
                stopping = true;
            }
            pending_play = pending_play || completed;
            selected = action == PLAYER_TRACK_NEXT ?
                       (selected + 1) % count : (selected + count - 1) % count;
            player_ui_set_loading(true);
            player_ui_select_source(source, tracks, selected);
            navigating = true;
            last_skip = xTaskGetTickCount();
            continue;
        }

        if (playing) {
            continue;
        }
        TickType_t now = xTaskGetTickCount();
        bool cloud_due = source == PLAYER_SOURCE_CLOUD && wifi_connection_is_ready() &&
                         (!checked_cloud || now - last_cloud_check >= pdMS_TO_TICKS(CLOUD_RESCAN_MS));
        bool usb_due = source == PLAYER_SOURCE_USB && now - last_scan >= pdMS_TO_TICKS(USB_RESCAN_MS);
        if (cloud_due && cloud_library_request_refresh()) {
            checked_cloud = true;
            last_cloud_check = now;
        }
        if (source == PLAYER_SOURCE_USB && (source_changed || usb_due) && !usb_library_scan_pending()) {
            last_scan = now;
            usb_library_request_scan();
        }
        if (source_changed || source == PLAYER_SOURCE_CLOUD || source == PLAYER_SOURCE_USB) {
            uint32_t scanned = player_source_scan(source);
            if (source_changed || tracks != scanned) {
                size_t index = player_source_track_index(tracks, selected);
                tracks = scanned;
                if (index == SIZE_MAX || !tracks) {
                    selected = 0;
                } else {
                    uint32_t bit = UINT32_C(1) << index;
                    selected = __builtin_popcount(tracks & (bit - 1)) % __builtin_popcount(tracks);
                    if (completed && !(tracks & bit)) {
                        /* The new selection already points to the next available slot. */
                        pending_play = true;
                        completed = false;
                    }
                }
                mp3_player_reset_info();
                player_ui_set_loading((tracks || source == PLAYER_SOURCE_BLUETOOTH) && pending_play);
                player_ui_select_source(source, tracks, selected);
            }
            source_changed = false;
        }
        if (source == PLAYER_SOURCE_BLUETOOTH) {
            if (pending_play) {
                pending_play = false;
                esp_err_t err = mp3_player_start_bluetooth();
                player_ui_set_loading(false);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "Could not start Bluetooth In: %s", esp_err_to_name(err));
                }
            }
            continue;
        }
        size_t count = (size_t)__builtin_popcount(tracks);
        if (!count) {
            continue;
        }
        if (completed) {
            selected = (selected + 1) % count;
            pending_play = true;
            mp3_player_reset_info();
            player_ui_set_loading(true);
            player_ui_select_source(source, tracks, selected);
        }
        if (navigating) {
            mp3_player_reset_info();
            player_ui_set_loading(pending_play);
            player_ui_select_source(source, tracks, selected);
            if (source == PLAYER_SOURCE_CLOUD && pending_play &&
                now - last_skip < pdMS_TO_TICKS(CLOUD_TRACK_SETTLE_MS)) {
                continue;
            }
            navigating = false;
        }
        bool ready = (source != PLAYER_SOURCE_CLOUD || wifi_connection_is_ready()) &&
                     (source != PLAYER_SOURCE_USB || !usb_library_scan_pending());
        if (pending_play && ready) {
            esp_err_t err = play_track(source, player_source_track_index(tracks, selected));
            pending_play = err != ESP_OK && source == PLAYER_SOURCE_CLOUD &&
                           !wifi_connection_is_ready();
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
    player_sources_init();
    uint32_t tracks = player_source_scan(PLAYER_SOURCE_CLOUD);
    player_ui_select_source(PLAYER_SOURCE_CLOUD, tracks, 0);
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

    static playlist_start_t start;
    start = (playlist_start_t){.controls_available = controls_available, .tracks = tracks};
    if (xTaskCreate(run_playlist, "playlist", PLAYLIST_STACK_BYTES, &start, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not start the playlist task");
    }
}
