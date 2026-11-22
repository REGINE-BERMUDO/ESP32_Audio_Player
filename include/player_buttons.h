#ifndef PLAYER_BUTTONS_H
#define PLAYER_BUTTONS_H

#include "esp_err.h"

/* Start the three active-low volume buttons. Call once after audio setup. */
esp_err_t player_buttons_start(void);

#endif
