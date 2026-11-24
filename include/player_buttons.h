#ifndef PLAYER_BUTTONS_H
#define PLAYER_BUTTONS_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum {
    PLAYER_TRACK_TOGGLE,
    PLAYER_TRACK_PREVIOUS,
    PLAYER_TRACK_NEXT,
    PLAYER_CHANGE_SOURCE,
} player_track_action_t;

/* Start the three active-low buttons. Call once after audio setup. */
esp_err_t player_buttons_start(void);
bool player_buttons_volume_mode(void);
bool player_buttons_wait_track_action(player_track_action_t *action, uint32_t timeout_ms);

#endif
