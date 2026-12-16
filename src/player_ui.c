#include "player_ui.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "mp3_player.h"
#include "oled_display.h"
#include "player_buttons.h"
#include "player_playlist.h"
#include "usb_library.h"
#include "wifi_connection.h"

#define UI_WIDTH 128
#define UI_HEIGHT 64
#define UI_MARGIN 4
#define UI_TILE_SIZE 24
#define UI_TITLE_X 34
#define UI_PROGRESS_WIDTH (UI_WIDTH - 2 * UI_MARGIN)
#define UI_THUMB_WIDTH 3
#define UI_BLUETOOTH_INDEX (SIZE_MAX - 1)

static const char *TAG = "PlayerUI";
static TaskHandle_t s_ui_task;
static atomic_uint s_selection;
static atomic_bool s_loading;
static lv_obj_t *s_track;
static lv_obj_t *s_artist;
static lv_obj_t *s_track_count;
static lv_obj_t *s_artwork;
static size_t s_drawn_track;
_Alignas(4) static uint8_t s_art_pixels[PLAYER_TRACK_ART_SIZE * PLAYER_TRACK_ART_SIZE];
static lv_obj_t *s_mode;
static lv_obj_t *s_status;
static lv_obj_t *s_transport;
static lv_obj_t *s_elapsed;
static lv_obj_t *s_duration;
static lv_obj_t *s_volume;
static lv_obj_t *s_progress_rail;
static lv_obj_t *s_progress_fill;
static lv_obj_t *s_progress_thumb;
static bool s_bluetooth_screen;
static uint32_t s_drawn_progress;
static uint32_t s_elapsed_ms;
static uint32_t s_elapsed_playback_id;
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
        lv_obj_set_style_text_font(label, &lv_font_montserrat_10, 0);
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

static lv_obj_t *add_block(lv_obj_t *screen, int x, int y, int width, int height, int radius)
{
    lv_obj_t *block = lv_obj_create(screen);
    if (block) {
        lv_obj_remove_style_all(block);
        lv_obj_set_pos(block, x, y);
        lv_obj_set_size(block, width, height);
        lv_obj_set_style_radius(block, radius, 0);
        lv_obj_set_style_bg_color(block, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(block, LV_OPA_COVER, 0);
    }
    return block;
}

static void update_time(lv_obj_t *label, uint32_t ms)
{
    unsigned seconds = ms / 1000u;
    char text[16];
    snprintf(text, sizeof(text), "%02u:%02u", seconds / 60u, seconds % 60u);
    update_label(label, text);
}

static void update_track(player_source_t source, size_t index, const player_track_t *track)
{
    char title[PLAYER_TITLE_BYTES];
    bool bluetooth = index == UI_BLUETOOTH_INDEX;
    if (bluetooth) {
        snprintf(title, sizeof(title), "Phone audio");
    } else {
        player_source_copy_title(source, index, title, sizeof(title));
    }
    if (index == s_drawn_track && strcmp(title, lv_label_get_text(s_track)) == 0) {
        return;
    }
    lv_point_t title_size;
    lv_text_get_size(&title_size, title, &lv_font_montserrat_14, 0, 0,
                     LV_COORD_MAX, LV_TEXT_FLAG_EXPAND);
    const lv_font_t *title_font = title_size.x > UI_WIDTH - UI_TITLE_X - UI_MARGIN
                                 ? &lv_font_montserrat_12 : &lv_font_montserrat_14;
    lv_obj_set_style_text_font(s_track, title_font, 0);
    update_label(s_track, title);
    update_label(s_artist, bluetooth ? "Pocket Player" : track ? track->artist : "");
    for (unsigned y = 0; y < PLAYER_TRACK_ART_SIZE; y++) {
        for (unsigned x = 0; x < PLAYER_TRACK_ART_SIZE; x++) {
            bool lit = track && (track->artwork[y] & (UINT16_C(0x8000) >> x));
            lv_canvas_set_px(s_artwork, (int32_t)x, (int32_t)y,
                             lit ? lv_color_black() : lv_color_white(), LV_OPA_COVER);
        }
    }
    s_drawn_track = index;
}

static void update_progress(uint32_t elapsed_ms, uint32_t total_ms)
{
    const unsigned travel = UI_PROGRESS_WIDTH - UI_THUMB_WIDTH;
    if (total_ms && elapsed_ms > total_ms) {
        elapsed_ms = total_ms;
    }
    update_time(s_elapsed, elapsed_ms);
    unsigned progress = total_ms ? (unsigned)((uint64_t)elapsed_ms * travel / total_ms) : 0;
    if (progress != s_drawn_progress) {
        lv_obj_set_width(s_progress_fill, progress + 1);
        lv_obj_set_x(s_progress_thumb, UI_MARGIN + progress);
        s_drawn_progress = progress;
    }
}

static const char *usb_status_text(void)
{
    switch (usb_library_status()) {
    case USB_LIBRARY_WAIT_CABLE: return "CONNECT USB";
    case USB_LIBRARY_WAIT_BRIDGE: return "RUN BRIDGE";
    case USB_LIBRARY_EMPTY: return "NO MP3S";
    case USB_LIBRARY_READY: return "READY";
    default: return "USB ERROR";
    }
}

static void update_now_playing(lv_timer_t *timer)
{
    (void)timer;
    unsigned selection = s_selection;
    size_t position = selection & 0xffu;
    player_source_t source = (selection >> 8) & 0xffu;
    bool bluetooth = source == PLAYER_SOURCE_BLUETOOTH;
    uint32_t tracks = selection >> 16;
    size_t index = bluetooth ? UI_BLUETOOTH_INDEX : player_source_track_index(tracks, position);
    const player_track_t *track = player_playlist_track(index);
    update_track(source, index, track);
    uint32_t duration_ms = source == PLAYER_SOURCE_USB ? usb_library_duration_ms(index) : 0;
    if (!duration_ms && track) {
        duration_ms = track->duration_ms;
    }
    if (duration_ms) {
        update_time(s_duration, duration_ms);
    } else {
        update_label(s_duration, "--:--");
    }
    if (bluetooth != s_bluetooth_screen) {
        lv_obj_t *progress_objects[] = {s_elapsed, s_duration, s_progress_rail,
                                        s_progress_fill, s_progress_thumb};
        for (size_t i = 0; i < sizeof(progress_objects) / sizeof(progress_objects[0]); ++i) {
            lv_obj_set_flag(progress_objects[i], LV_OBJ_FLAG_HIDDEN, bluetooth);
        }
        s_bluetooth_screen = bluetooth;
    }
    mp3_info_t info;
    bool playing = mp3_player_is_playing();
    bool paused = mp3_player_is_paused();
    bool opening = s_loading;
    bool have_info = tracks && !opening && mp3_player_get_info(&info);
    if (!have_info || info.playback_id != s_elapsed_playback_id) {
        s_elapsed_ms = 0;
    }
    if (have_info) {
        s_elapsed_playback_id = info.playback_id;
        if (info.elapsed_ms > s_elapsed_ms) {
            s_elapsed_ms = info.elapsed_ms;
        }
    }
    update_progress(s_elapsed_ms, duration_ms);
    char text[16];
    snprintf(text, sizeof(text), "%02u/%02u", tracks ? (unsigned)position + 1 : 0,
             (unsigned)__builtin_popcount(tracks));
    update_label(s_track_count, bluetooth ? "" : text);
    mp3_volume_state_t volume = mp3_player_get_volume_state();
    snprintf(text, sizeof(text), "%s %d%%", volume.muted ? "MUTED" : "VOL", volume.percent);
    update_label(s_volume, text);
    bool volume_mode = player_buttons_volume_mode();
#if CONFIG_IDF_TARGET_ESP32S3
    static const char *const source_names[] = {"CLOUD", "SPIFFS", "USB", "BT IN"};
    snprintf(text, sizeof(text), "%s %c", source_names[source], volume_mode ? 'V' : 'T');
    update_label(s_mode, text);
#else
    update_label(s_mode, volume_mode ? "VOLUME" : "TRACK");
#endif
    bool ready = source != PLAYER_SOURCE_CLOUD || wifi_connection_is_ready();
    bool loading = opening || (playing && s_elapsed_ms == 0);
    bool buffering = mp3_player_is_buffering();
    const char *status = "READY";
    if (bluetooth) {
        if (opening) {
            status = "LOADING";
        } else if (!playing) {
            status = "BT ERROR";
        } else if (mp3_player_bluetooth_active()) {
            status = "PLAYING";
        } else {
            status = mp3_player_bluetooth_paired() ? "PAIRED" : "PAIR PHONE";
        }
    } else if (!tracks) {
        status = opening ? "LOADING" : source == PLAYER_SOURCE_USB ? usb_status_text() : "NO TRACKS";
    } else if (!ready && (!playing || buffering || !have_info)) {
        status = "OFFLINE";
    } else if (paused && !opening) {
        status = "PAUSED";
    } else if (loading) {
        status = "LOADING";
    } else if (buffering) {
        status = "BUFFERING";
    } else if (playing) {
        status = "PLAYING";
    }
    update_label(s_status, status);
    bool show_transport = tracks && !volume_mode && ready && !opening &&
                          (paused || (!loading && !buffering));
    const char *transport = "";
    if (show_transport) {
        transport = playing && !paused ? LV_SYMBOL_PREV " " LV_SYMBOL_PAUSE " " LV_SYMBOL_NEXT
                                       : LV_SYMBOL_PREV " " LV_SYMBOL_PLAY " " LV_SYMBOL_NEXT;
    }
    update_label(s_transport, transport);
}

void player_ui_set_loading(bool loading)
{
    s_loading = loading;
}

void player_ui_select_source(player_source_t source, uint32_t tracks, size_t position)
{
    /* Publish source, available tracks and selection as one display snapshot. */
    _Static_assert(PLAYER_TRACK_LIMIT <= 16, "Track mask must fit in the UI snapshot");
    s_selection = (tracks << 16) | ((unsigned)source << 8) | (unsigned)position;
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
    lv_obj_t *tile = add_block(screen, UI_MARGIN, 12, UI_TILE_SIZE, UI_TILE_SIZE, 3);
    s_progress_rail = add_block(screen, UI_MARGIN, 41, UI_PROGRESS_WIDTH, 1, 0);
    s_progress_fill = add_block(screen, UI_MARGIN, 40, 1, 3, 0);
    s_progress_thumb = add_block(screen, UI_MARGIN, 39, UI_THUMB_WIDTH, 5, 1);

    s_mode = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_MARGIN, 0);
    s_volume = add_label(screen, "", LV_ALIGN_TOP_RIGHT, -UI_MARGIN, 0);
    s_track = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_TITLE_X, 11);
    s_artist = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_TITLE_X, 27);
    s_elapsed = add_label(screen, "", LV_ALIGN_TOP_LEFT, UI_MARGIN, 44);
    s_duration = add_label(screen, "", LV_ALIGN_TOP_RIGHT, -UI_MARGIN, 44);
    s_track_count = add_label(screen, "", LV_ALIGN_BOTTOM_RIGHT, -UI_MARGIN, 0);
    s_status = add_label(screen, "", LV_ALIGN_BOTTOM_LEFT, UI_MARGIN, 0);
    s_transport = add_label(screen, "", LV_ALIGN_BOTTOM_MID, 8, 0);
    s_artwork = lv_canvas_create(screen);
    if (!tile || !s_progress_rail || !s_progress_fill || !s_progress_thumb || !s_mode || !s_transport ||
        !s_track || !s_artist || !s_track_count || !s_artwork || !s_status ||
        !s_elapsed || !s_duration || !s_volume) {
        goto cleanup;
    }
    lv_obj_set_style_text_font(s_elapsed, &lv_font_unscii_8, 0);
    lv_obj_set_style_text_font(s_duration, &lv_font_unscii_8, 0);
    lv_obj_set_size(s_track, UI_WIDTH - UI_TITLE_X - UI_MARGIN, 16);
    lv_label_set_long_mode(s_track, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
    lv_obj_set_size(s_artist, UI_WIDTH - UI_TITLE_X - UI_MARGIN, 12);
    lv_label_set_long_mode(s_artist, LV_LABEL_LONG_MODE_DOTS);
    lv_canvas_set_buffer(s_artwork, s_art_pixels, PLAYER_TRACK_ART_SIZE, PLAYER_TRACK_ART_SIZE,
                         LV_COLOR_FORMAT_L8);
    const int art_inset = (UI_TILE_SIZE - PLAYER_TRACK_ART_SIZE) / 2;
    lv_obj_set_pos(s_artwork, UI_MARGIN + art_inset, 12 + art_inset);
    s_drawn_track = SIZE_MAX - 2;
    s_drawn_progress = UINT32_MAX;
    update_now_playing(NULL);

    lv_timer_t *timer = lv_timer_create(update_now_playing, 40, NULL);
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
