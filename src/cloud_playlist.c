#include "cloud_playlist.h"

#define CLOUD_BASE "https://xavieryyyyyy.github.io/pocket-player-demo/"

static const cloud_track_t s_tracks[] = {
    {
        "Risk It All", CLOUD_BASE "Bruno%20Mars%20-%20Risk%20It%20All%20%5BOfficial%20Music%20Video%5D.mp3",
        1641184, "\"6b038549-79c1a0\"",
    },
    {
        "Baby 123", CLOUD_BASE "GDK%20FT.%20MADAM%20SAUCE%20-%20BABY%20123%20%28LYRICS%29.mp3",
        226618, "\"6b038549-359fb2\"",
    },
    {
        "Closer", CLOUD_BASE "GEHLEE%20-%20Closer%20%28Official%20Music%20Video%29.mp3",
        1014946, "\"6b038549-574800\"",
    },
    {
        "Na Para Bang", CLOUD_BASE "Na%20Para%20Bang.mp3",
        272924, "\"6b038549-650471\"",
    },
    {
        "Alabang", CLOUD_BASE "RAPROJECT%20SIX%20-%20ALABANG%20%28Official%20Lyric%20Visualizer%29.mp3",
        264830, "\"6b038549-88c156\"",
    },
    {
        "Eyes Can't Lie", CLOUD_BASE "RAPROJECT%20SIX%20-%20EYES%20CAN%27T%20LIE%20%28Official%20Lyric%20Visualizer%29.mp3",
        380305, "\"6b038549-7d368c\"",
    },
};

size_t cloud_playlist_count(void)
{
    return sizeof(s_tracks) / sizeof(s_tracks[0]);
}

const cloud_track_t *cloud_playlist_track(size_t index)
{
    return index < cloud_playlist_count() ? &s_tracks[index] : NULL;
}
