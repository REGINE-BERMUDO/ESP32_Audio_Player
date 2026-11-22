#ifndef PLAYER_UI_H
#define PLAYER_UI_H

#include "esp_err.h"

/* Start the graphics task and show the initial screen. */
esp_err_t player_ui_start(const char *title);

#endif
