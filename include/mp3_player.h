#ifndef MP3_PLAYER_H
#define MP3_PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

typedef struct {
    uint32_t sample_rate;   /* Hz */
    int      channels;
    int      bitrate_kbps;
    uint32_t elapsed_ms;    /* Estimated position at the speaker. */
    uint32_t playback_id;
} mp3_info_t;

typedef struct {
    int percent;     /* Configured volume, even while muted. */
    bool muted;
} mp3_volume_state_t;

/* Sets up the I2S TX channel (Philips format, 16-bit stereo) for an external I2S DAC/amp. Call once. */
esp_err_t mp3_player_init(gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout);

/* Starts playing a file from the already-mounted SD card. Returns immediately; playback runs in
 * two background tasks (SD reader on core 0, decoder + I2S on core 1). */
esp_err_t mp3_player_start(const char *path);
esp_err_t mp3_player_start_usb(unsigned slot);
/* Route Bluetooth PCM from the WROOM through the same I2S speaker output. */
esp_err_t mp3_player_start_bluetooth(void);
bool mp3_player_bluetooth_active(void);
bool mp3_player_bluetooth_paired(void);

/* Start playback tasks. The reader opens the HTTPS stream in the background. */
esp_err_t mp3_player_start_url(const char *url);

/* Skip a known metadata prefix when the server still has the indexed file version. */
esp_err_t mp3_player_start_url_at(const char *url, uint32_t offset, const char *etag);

void mp3_player_stop();
bool mp3_player_is_playing();
/* Once playback is idle, consume its natural end-of-track notification. */
bool mp3_player_take_completion(void);
/* Pause or resume the active track while retaining its decoder and stream. */
esp_err_t mp3_player_set_paused(bool paused);
bool mp3_player_is_paused(void);
bool mp3_player_is_buffering(void);
void mp3_player_set_volume(int percent);   /* 0..100 */
int mp3_player_get_volume(void);
mp3_volume_state_t mp3_player_get_volume_state(void);
void mp3_player_toggle_mute(void);

/* Non-blocking snapshot for a display task. Returns false until the first frame has been decoded. */
bool mp3_player_get_info(mp3_info_t *out);
/* Clear the previous track's elapsed time once playback has stopped. */
void mp3_player_reset_info(void);

#endif
