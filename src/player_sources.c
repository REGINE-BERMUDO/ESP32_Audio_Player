#include "player_sources.h"

#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>

#include "cloud_library.h"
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
    if (source == PLAYER_SOURCE_BLUETOOTH) {
        return 0;
    }
    const size_t count = player_playlist_count();
    if (source == PLAYER_SOURCE_CLOUD) {
        return cloud_library_scan();
    }
    if (source == PLAYER_SOURCE_USB) {
        return usb_library_cached_tracks();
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

void player_source_copy_title(player_source_t source, size_t index, char *title, size_t size)
{
    const player_track_t *track = player_playlist_track(index);
    snprintf(title, size, "%s", track ? track->title : "");
    if (!track && source == PLAYER_SOURCE_USB) {
        usb_library_copy_title(index, title, size);
    } else if (!track && source == PLAYER_SOURCE_CLOUD) {
        cloud_library_copy_title(index, title, size);
    }
    for (size_t byte = 0; byte < size && title[byte]; ++byte) {
        if ((unsigned char)title[byte] < ' ') {
            title[byte] = ' ';
        }
    }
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
    if (source == PLAYER_SOURCE_USB && track_index < PLAYER_TRACK_LIMIT) {
        return mp3_player_start_usb((unsigned)track_index + 1);
    }
    const player_track_t *track = player_playlist_track(track_index);
    if (source == PLAYER_SOURCE_CLOUD) {
        if (track && track->url) {
            return mp3_player_start_url_at(track->url, track->audio_offset, track->etag);
        }
        char url[CLOUD_URL_BYTES];
        return cloud_library_copy_url(track_index, url) ? mp3_player_start_url(url) : ESP_ERR_NOT_FOUND;
    }
    if (source != PLAYER_SOURCE_FLASH || !track) {
        return ESP_ERR_NOT_FOUND;
    }
    char path[TRACK_PATH_SIZE];
    flash_path(path, track_index);
    return mp3_player_start(path);
}
