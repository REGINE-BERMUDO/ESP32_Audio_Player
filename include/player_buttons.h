#ifndef PLAYER_BUTTONS_H
#define PLAYER_BUTTONS_H

#include <stdbool.h>

#include "esp_err.h"

/* Start the three active-low buttons. Call once after audio setup. */
esp_err_t player_buttons_start(void);
bool player_buttons_volume_mode(void);

#endif
