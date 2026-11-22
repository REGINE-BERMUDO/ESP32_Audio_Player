#include "player_buttons.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mp3_player.h"

#define POLL_MS 10
#define DEBOUNCE_SAMPLES 3
#define VOLUME_STEP 5

enum {
    BUTTON_LEFT,
    BUTTON_MIDDLE,
    BUTTON_RIGHT,
    BUTTON_COUNT,
};

typedef struct {
    gpio_num_t pin;
    bool sampled_pressed;
    bool stable_pressed;
    unsigned samples;
} button_t;

static const char *TAG = "PlayerButtons";
static TaskHandle_t s_task;
static button_t s_buttons[BUTTON_COUNT] = {
    [BUTTON_LEFT] = {.pin = GPIO_NUM_32},
    [BUTTON_MIDDLE] = {.pin = GPIO_NUM_33},
    [BUTTON_RIGHT] = {.pin = GPIO_NUM_13},
};

/* Accept a change only after three matching samples. Report presses only. */
static bool new_press(button_t *button)
{
    bool pressed = gpio_get_level(button->pin) == 0;
    if (pressed != button->sampled_pressed) {
        button->sampled_pressed = pressed;
        button->samples = 1;
        return false;
    }
    if (pressed == button->stable_pressed || ++button->samples < DEBOUNCE_SAMPLES) {
        return false;
    }
    button->stable_pressed = pressed;
    return pressed;
}

static void change_volume(unsigned button, int *last_audible_volume)
{
    int volume = mp3_player_get_volume();
    if (volume > 0) {
        *last_audible_volume = volume;
    }

    if (button == BUTTON_MIDDLE) {
        volume = volume ? 0 : *last_audible_volume;
    } else {
        volume += (button == BUTTON_RIGHT) ? VOLUME_STEP : -VOLUME_STEP;
    }

    mp3_player_set_volume(volume);
    ESP_LOGI(TAG, "Volume %d%%", mp3_player_get_volume());
}

static void poll_buttons(void *arg)
{
    (void)arg;
    int last_audible_volume = VOLUME_STEP;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        for (unsigned i = 0; i < BUTTON_COUNT; i++) {
            if (new_press(&s_buttons[i])) {
                change_volume(i, &last_audible_volume);
            }
        }
        xTaskDelayUntil(&wake, pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t player_buttons_start(void)
{
    if (s_task) {
        return ESP_ERR_INVALID_STATE;
    }

    gpio_config_t config = {
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    for (unsigned i = 0; i < BUTTON_COUNT; i++) {
        config.pin_bit_mask |= UINT64_C(1) << s_buttons[i].pin;
    }
    esp_err_t err = gpio_config(&config);
    if (err != ESP_OK) {
        return err;
    }
    for (unsigned i = 0; i < BUTTON_COUNT; i++) {
        bool pressed = gpio_get_level(s_buttons[i].pin) == 0;
        s_buttons[i].sampled_pressed = pressed;
        s_buttons[i].stable_pressed = pressed;
    }
    if (xTaskCreate(poll_buttons, "player_buttons", 3072, NULL, 2, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
