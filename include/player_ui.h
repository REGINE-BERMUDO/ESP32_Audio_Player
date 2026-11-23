#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

/* Start the graphics task and show the initial screen. */
esp_err_t player_ui_start(void);
void player_ui_select_track(size_t index);
void player_ui_set_loading(bool loading);

#endif
