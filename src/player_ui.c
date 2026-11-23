#include "player_ui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "cloud_playlist.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "mp3_player.h"
#include "oled_display.h"
#include "player_buttons.h"
#include "wifi_connection.h"

#define UI_WIDTH 128
#define UI_HEIGHT 64
#define UI_MARGIN 4
#define UI_ART_X 5
#define UI_TITLE_X 27

static const char *TAG = "PlayerUI";
static TaskHandle_t s_ui_task;
static atomic_uint s_track_index;
static atomic_bool s_loading;
static lv_obj_t *s_track;
static lv_obj_t *s_track_count;
static lv_obj_t *s_artwork;
static size_t s_drawn_track;
_Alignas(4) static uint8_t s_art_pixels[CLOUD_TRACK_ART_SIZE * CLOUD_TRACK_ART_SIZE];
static lv_obj_t *s_mode;
static lv_obj_t *s_status;
static lv_obj_t *s_elapsed;
static lv_obj_t *s_volume;
_Alignas(4) static uint8_t s_draw_buffer[UI_WIDTH * UI_HEIGHT];
static uint8_t s_oled_frame[UI_WIDTH * UI_HEIGHT / 8];

/* The SSD1306 packs each group of eight vertical pixels into a byte. */
static void flush_oled(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area; /* Full-screen L8 render mode. */
    memset(s_oled_frame, 0, sizeof(s_oled_frame));
    for (int y = 0; y < UI_HEIGHT; y++) {
        for (int x = 0; x < UI_WIDTH; x++) {
            if (pixels[y * UI_WIDTH + x] >= 128) {
                s_oled_frame[(y / 8) * UI_WIDTH + x] |= (uint8_t)(1u << (y % 8));
            }
        }
    }
    esp_err_t err = oled_display_draw_frame(s_oled_frame, sizeof(s_oled_frame));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OLED transfer failed: %s", esp_err_to_name(err));
    }
    lv_display_flush_ready(display);
}

static uint32_t ui_tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void ui_task(void *arg)
{
    (void)arg;
    while (true) {
        lv_timer_handler();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static lv_obj_t *add_label(lv_obj_t *screen, const char *text,
                           lv_align_t align, int x, int y)
{
    lv_obj_t *label = lv_label_create(screen);
    if (label) {
        lv_label_set_text(label, text);
        lv_obj_set_style_text_font(label, &lv_font_unscii_8, 0);
        lv_obj_set_style_text_color(label, lv_color_white(), 0);
        lv_obj_align(label, align, x, y);
    }
    return label;
}

static void update_label(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text) != 0) {
        lv_label_set_text(label, text);
    }
}

static void update_track(size_t index)
{
    if (index == s_drawn_track) {
        return;
    }
    const cloud_track_t *track = cloud_playlist_track(index);
    update_label(s_track, track->title);
    char count[16];
    snprintf(count, sizeof(count), "%02u/%02u", (unsigned)(index + 1),
             (unsigned)cloud_playlist_count());
    update_label(s_track_count, count);

    for (unsigned y = 0; y < CLOUD_TRACK_ART_SIZE; y++) {
        for (unsigned x = 0; x < CLOUD_TRACK_ART_SIZE; x++) {
            bool lit = track->artwork[y] & (UINT16_C(0x8000) >> x);
            lv_canvas_set_px(s_artwork, (int32_t)x, (int32_t)y,
                             lit ? lv_color_white() : lv_color_black(), LV_OPA_COVER);
        }
    }
    s_drawn_track = index;
}

static void update_now_playing(lv_timer_t *timer)
{
    (void)timer;
    update_track(s_track_index);
    mp3_info_t info;
    bool playing = mp3_player_is_playing();
    bool paused = mp3_player_is_paused();
    bool have_info = mp3_player_get_info(&info);
    unsigned seconds = have_info ? info.elapsed_ms / 1000u : 0u;

    char text[16];
    snprintf(text, sizeof(text), "%02u:%02u", seconds / 60u, seconds % 60u);
    update_label(s_elapsed, text);
    mp3_volume_state_t volume = mp3_player_get_volume_state();
    snprintf(text, sizeof(text), "%s %d%%", volume.muted ? "MUTE" : "VOL", volume.percent);
    update_label(s_volume, text);
    update_label(s_mode, player_buttons_volume_mode() ? "CLOUD VOL" : "CLOUD TRK");
    const char *status = "IDLE";
    if (paused) {
        status = "PAUSE";
    } else if (!wifi_connection_is_ready()) {
        status = "OFFLN";
    } else if (s_loading || mp3_player_is_buffering() || (playing && !have_info)) {
        status = "LOAD";
    } else if (playing) {
        status = "PLAY";
    }
    update_label(s_status, status);
}

void player_ui_set_loading(bool loading)
{
    s_loading = loading;
}

void player_ui_select_track(size_t index)
{
    if (index < cloud_playlist_count()) {
        s_track_index = (unsigned)index;
    }
}

esp_err_t player_ui_start(void)
{
    if (s_ui_task) {
        return ESP_ERR_INVALID_STATE;
    }

    lv_init();
    lv_tick_set_cb(ui_tick_ms);
    lv_display_t *display = lv_display_create(UI_WIDTH, UI_HEIGHT);
    if (!display) {
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(display, LV_COLOR_FORMAT_L8);
    lv_display_set_buffers(display, s_draw_buffer, NULL, sizeof(s_draw_buffer),
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush_oled);

    lv_obj_t *screen = lv_display_get_screen_active(display);
    lv_obj_set_style_bg_color(screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    const int divider_rows[] = {13, 50};
    for (size_t i = 0; i < sizeof(divider_rows) / sizeof(divider_rows[0]); i++) {
        lv_obj_t *divider = lv_obj_create(screen);
        if (!divider) {
            goto cleanup;
        }
        lv_obj_remove_style_all(divider);
        lv_obj_set_size(divider, UI_WIDTH - 2 * UI_MARGIN, 1);
        lv_obj_set_pos(divider, UI_MARGIN, divider_rows[i]);
        lv_obj_set_style_bg_color(divider, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(divider, LV_OPA_COVER, 0);
    }

    s_mode = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_MARGIN, 2);
    s_track = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_TITLE_X, 20);
    s_track_count = add_label(screen, "", LV_ALIGN_TOP_RIGHT, -UI_MARGIN, 40);
    s_artwork = lv_canvas_create(screen);
    s_status = add_label(screen, "", LV_ALIGN_TOP_RIGHT, -UI_MARGIN, 2);
    s_elapsed = add_label(screen, "", LV_ALIGN_BOTTOM_LEFT, UI_MARGIN, -2);
    s_volume = add_label(screen, "", LV_ALIGN_BOTTOM_RIGHT, -UI_MARGIN, -2);
    if (!s_mode || !s_track || !s_track_count || !s_artwork || !s_status ||
        !s_elapsed || !s_volume) {
        goto cleanup;
    }
    lv_obj_set_size(s_track, UI_WIDTH - UI_TITLE_X - UI_MARGIN, 18);
    lv_label_set_long_mode(s_track, LV_LABEL_LONG_MODE_DOTS);
    lv_canvas_set_buffer(s_artwork, s_art_pixels, CLOUD_TRACK_ART_SIZE, CLOUD_TRACK_ART_SIZE,
                         LV_COLOR_FORMAT_L8);
    lv_obj_set_pos(s_artwork, UI_ART_X, 23);
    lv_obj_set_style_outline_width(s_artwork, 1, 0);
    lv_obj_set_style_outline_color(s_artwork, lv_color_white(), 0);
    s_drawn_track = SIZE_MAX;
    update_now_playing(NULL);

    lv_timer_t *timer = lv_timer_create(update_now_playing, 100, NULL);
    if (!timer) {
        goto cleanup;
    }
    if (xTaskCreatePinnedToCore(ui_task, "player_ui", 6144, NULL, 3, &s_ui_task, 0) != pdPASS) {
        lv_timer_delete(timer);
        goto cleanup;
    }
    ESP_LOGI(TAG, "LVGL UI started");
    return ESP_OK;

cleanup:
    lv_display_delete(display);
    return ESP_ERR_NO_MEM;
}
