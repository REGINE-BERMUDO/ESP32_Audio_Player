#include "player_playlist.h"

#define CLOUD_BASE "https://xavieryyyyyy.github.io/pocket-player-demo/"

static const player_track_t s_tracks[] = {
    {
        "Risk It All", CLOUD_BASE "Bruno%20Mars%20-%20Risk%20It%20All%20%5BOfficial%20Music%20Video%5D.mp3",
        1641184, "\"6b038549-79c1a0\"",
        "Bruno Mars", 210720,
        {
            0x0000, 0x0000, 0x0e38, 0x1144, 0x2082, 0x2102, 0x2182, 0x3ebe,
            0x1064, 0x0848, 0x0410, 0x0220, 0x0140, 0x0080, 0x0000, 0x0000,
        },
    },
    {
        "Baby 123", CLOUD_BASE "GDK%20FT.%20MADAM%20SAUCE%20-%20BABY%20123%20%28LYRICS%29.mp3",
        226618, "\"6b038549-359fb2\"",
        "GDK, M. Sauce", 193992,
        {
            0x0000, 0x0000, 0x0000, 0x0000, 0x118c, 0x3042, 0x1086, 0x1102,
            0x39cc, 0x0000, 0x0000, 0x1ff8, 0x0000, 0x07e0, 0x0000, 0x0000,
        },
    },
    {
        "Closer", CLOUD_BASE "GEHLEE%20-%20Closer%20%28Official%20Music%20Video%29.mp3",
        1014946, "\"6b038549-574800\"",
        "GEHLEE", 193202,
        {
            0x0000, 0x0000, 0x0000, 0x0e70, 0x1188, 0x2184, 0x2184, 0x2184,
            0x2184, 0x2184, 0x2184, 0x1188, 0x0e70, 0x0000, 0x0000, 0x0000,
        },
    },
    {
        "Na Para Bang", CLOUD_BASE "Na%20Para%20Bang.mp3",
        272924, "\"6b038549-650471\"",
        "Mariah Deborah", 228232,
        {
            0x0000, 0x0000, 0x03c0, 0x0430, 0x0408, 0x0808, 0x0010, 0x0010,
            0x0060, 0x0080, 0x0080, 0x0000, 0x0080, 0x0080, 0x0000, 0x0000,
        },
    },
    {
        "Alabang", CLOUD_BASE "RAPROJECT%20SIX%20-%20ALABANG%20%28Official%20Lyric%20Visualizer%29.mp3",
        264830, "\"6b038549-88c156\"",
        "RAPROJECT SIX", 276024,
        {
            0x0000, 0x0000, 0x00f0, 0x0090, 0x1ed0, 0x1290, 0x1ad0, 0x129e,
            0x7ac2, 0x428a, 0x4382, 0x4002, 0x7ffe, 0x0000, 0x7ffe, 0x0000,
        },
    },
    {
        "Eyes Can't Lie", CLOUD_BASE "RAPROJECT%20SIX%20-%20EYES%20CAN%27T%20LIE%20%28Official%20Lyric%20Visualizer%29.mp3",
        380305, "\"6b038549-7d368c\"",
        "RAPROJECT SIX", 273215,
        {
            0x0000, 0x0000, 0x0000, 0x0000, 0x03e0, 0x0c18, 0x1084, 0x2144,
            0x42a2, 0x2144, 0x1084, 0x0c18, 0x03e0, 0x0000, 0x0000, 0x0000,
        },
    },
    {
        .title = "Dahon Na Laya",
        .artist = "Halamana",
        .duration_ms = 229620,
        .artwork = {
            0x0000, 0x0000, 0x007c, 0x0184, 0x020c, 0x0438, 0x08c8, 0x1188,
            0x2310, 0x2620, 0x3cc0, 0x3900, 0x1200, 0x2400, 0x4000, 0x0000,
        },
    },
};

size_t player_playlist_count(void)
{
    return sizeof(s_tracks) / sizeof(s_tracks[0]);
}

const player_track_t *player_playlist_track(size_t index)
{
    return index < player_playlist_count() ? &s_tracks[index] : NULL;
}
