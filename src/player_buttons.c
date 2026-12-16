#include "player_buttons.h"

#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mp3_player.h"
#include "player_pins.h"

#define POLL_MS 10
#define DEBOUNCE_SAMPLES 3
#define HOLD_DELAY_MS 350
#define REPEAT_MS 80
#define DOUBLE_CLICK_MS 300
#define SOURCE_HOLD_MS 800
#define TRACK_ACTION_QUEUE_LENGTH 8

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
    TickType_t last_step;
    TickType_t repeat_delay;
} button_t;

static const char *TAG = "PlayerButtons";
static TaskHandle_t s_task;
static QueueHandle_t s_track_actions;
static atomic_bool s_volume_mode = true;
static button_t s_buttons[BUTTON_COUNT] = {
    [BUTTON_LEFT] = {.pin = PLAYER_LEFT},
    [BUTTON_MIDDLE] = {.pin = PLAYER_MIDDLE},
    [BUTTON_RIGHT] = {.pin = PLAYER_RIGHT},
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

static bool volume_step_due(button_t *button, TickType_t now)
{
    if (new_press(button)) {
        button->last_step = now;
        button->repeat_delay = pdMS_TO_TICKS(HOLD_DELAY_MS);
        return true;
    }
    if (!button->sampled_pressed || !button->stable_pressed ||
        !button->repeat_delay || now - button->last_step < button->repeat_delay) {
        return false;
    }
    button->last_step = now;
    button->repeat_delay = pdMS_TO_TICKS(REPEAT_MS);
    return true;
}

bool player_buttons_volume_mode(void)
{
    return s_volume_mode;
}

bool player_buttons_wait_track_action(player_track_action_t *action, uint32_t timeout_ms)
{
    TickType_t wait = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return s_track_actions && xQueueReceive(s_track_actions, action, wait) == pdTRUE;
}

static void send_track_action(player_track_action_t action)
{
    if (xQueueSend(s_track_actions, &action, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Playback controls are busy");
    }
}

static void volume_action(unsigned button)
{
    mp3_volume_state_t previous = mp3_player_get_volume_state();
    if (button == BUTTON_MIDDLE) {
        mp3_player_toggle_mute();
    } else {
        int step = (button == BUTTON_RIGHT) ? 1 : -1;
        mp3_player_set_volume(previous.percent + step);
    }
    mp3_volume_state_t volume = mp3_player_get_volume_state();
    if (volume.percent != previous.percent || volume.muted != previous.muted) {
        ESP_LOGI(TAG, "Volume %d%%%s", volume.percent, volume.muted ? " (muted)" : "");
    }
}

static void middle_single_click(void)
{
    if (s_volume_mode) {
        volume_action(BUTTON_MIDDLE);
    } else {
        send_track_action(PLAYER_TRACK_TOGGLE);
    }
}

static void handle_middle(bool pressed, TickType_t now)
{
    static bool pending;
    static bool down, source_sent;
    static TickType_t pressed_at, released_at;

    if (pressed) {
        down = true;
        source_sent = false;
        pressed_at = now;
    }
    if (down && s_buttons[BUTTON_MIDDLE].stable_pressed) {
#if CONFIG_IDF_TARGET_ESP32S3
        if (!source_sent && now - pressed_at >= pdMS_TO_TICKS(SOURCE_HOLD_MS)) {
            source_sent = true;
            pending = false;
            send_track_action(PLAYER_CHANGE_SOURCE);
        }
#else
        (void)pressed_at;
#endif
        return;
    }

    if (pending && now - released_at >= pdMS_TO_TICKS(DOUBLE_CLICK_MS)) {
        pending = false;
        middle_single_click();
    }
    if (down && !source_sent) {
        if (pending) {
            pending = false;
            s_volume_mode = !s_volume_mode;
            ESP_LOGI(TAG, "Controls: %s", s_volume_mode ? "volume" : "playback");
        } else {
            pending = true;
            released_at = now;
        }
    }
    down = false;
}

static void poll_buttons(void *arg)
{
    (void)arg;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        TickType_t now = xTaskGetTickCount();
        handle_middle(new_press(&s_buttons[BUTTON_MIDDLE]), now);
        for (unsigned i = 0; i < BUTTON_COUNT; i++) {
            if (i == BUTTON_MIDDLE) {
                continue;
            }
            button_t *button = &s_buttons[i];
            if (!s_volume_mode) {
                /* Track releases in playback mode so a held key cannot repeat on return. */
                if (new_press(button)) {
                    send_track_action(i == BUTTON_LEFT ? PLAYER_TRACK_PREVIOUS : PLAYER_TRACK_NEXT);
                }
                button->repeat_delay = 0;
            } else if (volume_step_due(button, now)) {
                volume_action(i);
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
    s_track_actions = xQueueCreate(TRACK_ACTION_QUEUE_LENGTH, sizeof(player_track_action_t));
    if (!s_track_actions) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(poll_buttons, "player_buttons", 3072, NULL, 2, &s_task) != pdPASS) {
        vQueueDelete(s_track_actions);
        s_track_actions = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
