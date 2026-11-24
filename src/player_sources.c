#include "player_sources.h"

#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_spiffs.h"
#include "mp3_player.h"
#include "player_playlist.h"
#include "sdkconfig.h"
#include "usb_library.h"

#define MUSIC_PATH "/music"
#define TRACK_PATH_SIZE 32

static bool s_flash_mounted;

void player_sources_init(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    const esp_vfs_spiffs_conf_t config = {
        .base_path = MUSIC_PATH,
        .partition_label = "music",
        .max_files = 2,
        .format_if_mount_failed = false,
    };
    esp_err_t err = esp_vfs_spiffs_register(&config);
    s_flash_mounted = err == ESP_OK;
    if (!s_flash_mounted) {
        ESP_LOGW("Sources", "SPIFFS unavailable: %s", esp_err_to_name(err));
    }
    err = usb_library_init();
    if (err != ESP_OK) {
        ESP_LOGW("Sources", "USB library unavailable: %s", esp_err_to_name(err));
    }
#endif
}

static void flash_path(char path[TRACK_PATH_SIZE], size_t index)
{
    snprintf(path, TRACK_PATH_SIZE, MUSIC_PATH "/track%02u.mp3", (unsigned)index + 1);
}

uint32_t player_source_scan(player_source_t source)
{
    const size_t count = player_playlist_count();
    const uint32_t catalog = (UINT32_C(1) << count) - 1;
    if (source == PLAYER_SOURCE_CLOUD) {
        uint32_t tracks = 0;
        for (size_t index = 0; index < count; ++index) {
            if (player_playlist_track(index)->url) {
                tracks |= UINT32_C(1) << index;
            }
        }
        return tracks;
    }
    if (source == PLAYER_SOURCE_USB) {
        return usb_library_scan() & catalog;
    }
    uint32_t tracks = 0;
    if (s_flash_mounted) {
        for (size_t index = 0; index < count; ++index) {
            char path[TRACK_PATH_SIZE];
            struct stat info;
            flash_path(path, index);
            if (stat(path, &info) == 0 && S_ISREG(info.st_mode) && info.st_size > 0) {
                tracks |= UINT32_C(1) << index;
            }
        }
    }
    return tracks;
}

size_t player_source_track_index(uint32_t tracks, size_t position)
{
    while (tracks) {
        size_t first = (size_t)__builtin_ctz(tracks);
        if (position == 0) {
            return first;
        }
        --position;
        tracks &= tracks - 1;
    }
    return SIZE_MAX;
}

esp_err_t player_source_play(player_source_t source, size_t track_index)
{
    const player_track_t *track = player_playlist_track(track_index);
    if (!track || (source == PLAYER_SOURCE_CLOUD && !track->url)) {
        return ESP_ERR_NOT_FOUND;
    }
    if (source == PLAYER_SOURCE_CLOUD) {
        return mp3_player_start_url_at(track->url, track->audio_offset, track->etag);
    }
    if (source == PLAYER_SOURCE_USB) {
        return mp3_player_start_usb((unsigned)track_index + 1);
    }
    char path[TRACK_PATH_SIZE];
    flash_path(path, track_index);
    return mp3_player_start(path);
}
