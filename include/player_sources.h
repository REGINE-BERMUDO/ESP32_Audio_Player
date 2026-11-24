#ifndef PLAYER_SOURCES_H
#define PLAYER_SOURCES_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    PLAYER_SOURCE_CLOUD,
    PLAYER_SOURCE_FLASH,
    PLAYER_SOURCE_USB,
    PLAYER_SOURCE_COUNT,
} player_source_t;

void player_sources_init(void);
uint32_t player_source_scan(player_source_t source);
size_t player_source_track_index(uint32_t tracks, size_t position);
esp_err_t player_source_play(player_source_t source, size_t track_index);

#endif
