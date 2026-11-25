#ifndef CLOUD_LIBRARY_H
#define CLOUD_LIBRARY_H

#include <stdbool.h>
#include "player_playlist.h"

#define CLOUD_PAGES_BASE "https://xavieryyyyyy.github.io/pocket-player-demo/"
#define CLOUD_URL_BYTES 840

uint32_t cloud_library_scan(void);
bool cloud_library_request_refresh(void);
void cloud_library_copy_title(size_t index, char *title, size_t size);
bool cloud_library_copy_url(size_t index, char url[CLOUD_URL_BYTES]);

#endif
