#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "player_sources.h"

/* Start the graphics task and show the initial screen. */
esp_err_t player_ui_start(void);
void player_ui_select_source(player_source_t source, uint32_t tracks, size_t position);
void player_ui_set_loading(bool loading);

#endif
