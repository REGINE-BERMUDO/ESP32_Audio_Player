#ifndef CLOUD_PLAYLIST_H
#define CLOUD_PLAYLIST_H

#include <stddef.h>
#include <stdint.h>

#define CLOUD_TRACK_ART_SIZE 16

typedef struct {
    const char *title;
    const char *url;
    uint32_t audio_offset;
    const char *etag;
    const char *artist;
    uint32_t duration_ms;
    uint16_t artwork[CLOUD_TRACK_ART_SIZE]; /* One row per word, left pixel in bit 15. */
} cloud_track_t;

size_t cloud_playlist_count(void);
const cloud_track_t *cloud_playlist_track(size_t index);

#endif
