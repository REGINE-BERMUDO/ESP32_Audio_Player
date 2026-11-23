#ifndef CLOUD_PLAYLIST_H
#define CLOUD_PLAYLIST_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *title;
    const char *url;
    uint32_t audio_offset;
    const char *etag;
} cloud_track_t;

size_t cloud_playlist_count(void);
const cloud_track_t *cloud_playlist_track(size_t index);

#endif
