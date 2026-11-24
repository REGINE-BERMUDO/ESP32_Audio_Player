#ifndef PLAYER_PLAYLIST_H
#define PLAYER_PLAYLIST_H

#include <stddef.h>
#include <stdint.h>

#define PLAYER_TRACK_ART_SIZE 16
#define PLAYER_TRACK_LIMIT 16
#define PLAYER_TITLE_BYTES 64
#define PLAYER_NUMBERED_TRACKS 7

typedef struct {
    const char *title;
    const char *url;          /* NULL for tracks available only from local sources. */
    uint32_t audio_offset;
    const char *etag;
    const char *artist;
    uint32_t duration_ms;
    uint16_t artwork[PLAYER_TRACK_ART_SIZE]; /* One row per word, left pixel in bit 15. */
} player_track_t;

size_t player_playlist_count(void);
const player_track_t *player_playlist_track(size_t index);

#endif
