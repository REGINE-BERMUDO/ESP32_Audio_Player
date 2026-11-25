#include "mp3_player.h"
#include "bluetooth_link.h"

#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "usb_library.h"
#include "wifi_connection.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_ONLY_MP3     /* drop layer 1/2 code */
#define MINIMP3_NO_SIMD      /* no SIMD paths on Xtensa */
#include "minimp3.h"

static const char *TAG = "mp3_player";

/* ---------------------------- tunables ---------------------------- */
#define FLASH_READ_AHEAD_BYTES (24 * 1024)
#define USB_READ_AHEAD_BYTES (64 * 1024)
#define HTTP_READ_AHEAD_BYTES (24 * 1024)
#define HTTP_EXTRA_READ_AHEAD_BYTES (48 * 1024)
#define HTTP_HEAP_RESERVE_BYTES (112 * 1024)
#define HTTP_REFILL_BYTES (16 * 1024)
#define USB_REFILL_BYTES (3 * USB_LIBRARY_BLOCK_SIZE)
#define USB_RECONNECT_MS 5000
#define USB_CATALOG_POLL_MS 1000
#define READ_CHUNK_BYTES     4096
#define HTTP_READ_CHUNK_BYTES 1024
#define HTTP_TIMEOUT_MS      5000
#define HTTP_READ_TIMEOUT_MS 300
#define HTTP_STALL_MS        4000
#define HTTP_RECONNECT_MS    20000
#define HTTP_RESUME_TIMEOUT_MS 2500
#define HTTP_RETRY_DELAY_MS  250
#define MP3_IN_BYTES         8192          /* decoder input window */
#define MP3_LOOKAHEAD_BYTES  6144          /* Retain enough data to sync across frame boundaries. */
#define MAX_PCM_FRAMES       1152          /* samples per channel in one MPEG-1 layer 3 frame */

#define DECODER_STACK_BYTES  (24 * 1024)   /* minimp3 keeps large scratch data on the stack */
#define DECODER_PRIO         6
#define DECODER_CORE         1
#define READER_STACK_BYTES   4096
#define HTTP_READER_STACK_BYTES 6144
#define READER_PRIO          5
#define READER_CORE          0

#define DMA_DESC_NUM         8             /* 8 x 480 frames = ~87 ms of audio at 44.1 kHz */
#define DMA_FRAME_NUM        480
#define I2S_WRITE_TIMEOUT_MS 250
#define GAIN_FULL_SCALE      65536
#define GAIN_RAMP_MS         5

#define PAUSE_POLL_MS        20
#define LOG_DECODE_TIMING    1             /* log avg/max decode time vs. the per-frame budget */
#define LOG_TIMING_FRAMES    200
/* ------------------------------------------------------------------ */

typedef struct {
    int                  fd;
    unsigned             usb_slot;
    uint32_t             playback_id;
    esp_http_client_handle_t http;
    char                 *url;
    char                 *initial_etag;
    uint32_t             initial_offset;
    char                 http_etag[80];
    int64_t              http_range_start;
    uint64_t             http_next_byte;
    StreamBufferHandle_t sb;
    SemaphoreHandle_t    reader_done;
    uint8_t             *chunk;       /* DMA-capable when reading from SD */
    atomic_bool          eof;         /* reader will produce no more bytes */
    atomic_bool          read_error;
    atomic_bool          stop;        /* decoder tells the reader to quit */
    atomic_uint          owners;      /* decoder and reader may leave independently */
} play_ctx_t;

typedef struct {
    mp3_info_t info;
    uint64_t queued_us;
    int64_t queued_at_us;
    uint32_t dma_tail_us;
} playback_snapshot_t;

static i2s_chan_handle_t s_tx;
#if CONFIG_IDF_TARGET_ESP32S3
static bool s_bluetooth_enable_ready;
static atomic_bool s_bluetooth_is_paired;
static atomic_bool s_bluetooth_has_audio;
#endif
static uint32_t          s_rate = 44100;
static uint32_t          s_next_playback_id;
static int64_t           s_last_pcm_write_us;
static bool              s_i2s_on;
static int               s_pcm_gain;
static atomic_bool       s_stop;
static atomic_bool       s_playing;
static atomic_bool       s_completed;
static atomic_bool       s_paused;
static atomic_bool       s_buffering;
static atomic_bool       s_https_reader_busy;
/* Keep the volume and mute flag in one word for the audio and OLED tasks. */
#define VOLUME_MUTED_BIT (1u << 7)
static atomic_uint       s_volume_state = 80;
static QueueHandle_t     s_info_q;

/* ------------------------------------------------------------------ */
/* I2S output                                                          */
/* ------------------------------------------------------------------ */

esp_err_t mp3_player_init(gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout)
{
    if (s_tx) {
        return ESP_ERR_INVALID_STATE;
    }

    s_info_q = xQueueCreate(1, sizeof(playback_snapshot_t));
    ESP_RETURN_ON_FALSE(s_info_q, ESP_ERR_NO_MEM, TAG, "info queue");

    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    cc.dma_desc_num  = DMA_DESC_NUM;
    cc.dma_frame_num = DMA_FRAME_NUM;
    cc.auto_clear_after_cb = true; /* Output silence when the queued PCM runs out. */
    esp_err_t err = i2s_new_channel(&cc, &s_tx, NULL);
    if (err != ESP_OK) {
        goto cleanup;
    }

    i2s_std_config_t std = {
        .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(44100),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = bclk,
            .ws   = ws,
            .dout = dout,
            .din  = I2S_GPIO_UNUSED,
        },
    };
    err = i2s_channel_init_std_mode(s_tx, &std);
    if (err != ESP_OK) {
        i2s_del_channel(s_tx);
        s_tx = NULL;
        goto cleanup;
    }
#if CONFIG_IDF_TARGET_ESP32S3
    const gpio_config_t enable = {
        .pin_bit_mask = UINT64_C(1) << BLUETOOTH_S3_ENABLE,
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    err = gpio_config(&enable);
    if (err == ESP_OK) {
        err = gpio_set_level(BLUETOOTH_S3_ENABLE, 0);
    }
    s_bluetooth_enable_ready = err == ESP_OK;
    if (!s_bluetooth_enable_ready) {
        ESP_LOGW(TAG, "Bluetooth enable pin unavailable: %s", esp_err_to_name(err));
    }
#endif

    s_rate   = 44100;
    s_i2s_on = false;      /* enabled lazily by set_rate() */
    return ESP_OK;

cleanup:
    vQueueDelete(s_info_q);
    s_info_q = NULL;
    return err;
}

void mp3_player_set_volume(int percent)
{
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    unsigned state = atomic_load(&s_volume_state);
    while (!atomic_compare_exchange_weak(&s_volume_state, &state,
                                         (state & VOLUME_MUTED_BIT) | (unsigned)percent)) {
        /* Preserve any mute change that raced this volume update. */
    }
}

int mp3_player_get_volume(void)
{
    return mp3_player_get_volume_state().percent;
}

mp3_volume_state_t mp3_player_get_volume_state(void)
{
    unsigned state = atomic_load(&s_volume_state);
    return (mp3_volume_state_t){
        .percent = (int)(state & ~VOLUME_MUTED_BIT),
        .muted = (state & VOLUME_MUTED_BIT) != 0,
    };
}

void mp3_player_toggle_mute(void)
{
    atomic_fetch_xor(&s_volume_state, VOLUME_MUTED_BIT);
}

void mp3_player_stop()       { s_stop = true; }
bool mp3_player_is_playing() { return s_playing; }

bool mp3_player_take_completion(void)
{
    return atomic_exchange(&s_completed, false);
}

esp_err_t mp3_player_set_paused(bool paused)
{
    if (!s_playing) {
        return ESP_ERR_INVALID_STATE;
    }
    s_paused = paused;
    return ESP_OK;
}

bool mp3_player_is_paused(void)
{
    return s_playing && s_paused;
}

bool mp3_player_is_buffering(void)
{
    return s_playing && s_buffering;
}

static uint32_t speaker_elapsed_ms(const playback_snapshot_t *snapshot, int64_t now_us)
{
    int64_t since_write = now_us - snapshot->queued_at_us;
    if (since_write < 0) {
        since_write = 0;
    }
    uint64_t remaining_us = since_write < snapshot->dma_tail_us ?
                            snapshot->dma_tail_us - (uint64_t)since_write : 0;
    uint64_t played_us = snapshot->queued_us > remaining_us ?
                         snapshot->queued_us - remaining_us : 0;
    return (uint32_t)(played_us / 1000);
}

bool mp3_player_get_info(mp3_info_t *out)
{
    playback_snapshot_t snapshot;
    if (!out || !s_info_q || xQueuePeek(s_info_q, &snapshot, 0) != pdTRUE) {
        return false;
    }
    *out = snapshot.info;
    out->elapsed_ms = speaker_elapsed_ms(&snapshot, esp_timer_get_time());
    return true;
}

void mp3_player_reset_info(void)
{
    if (s_info_q && !s_playing) {
        xQueueReset(s_info_q);
    }
}

/* The I2S clock can only be reconfigured while the channel is disabled. */
static esp_err_t prepare_rate(uint32_t hz)
{
    if (hz == s_rate && s_i2s_on) {
        return ESP_OK;
    }
    if (s_i2s_on) {
        ESP_RETURN_ON_ERROR(i2s_channel_disable(s_tx), TAG, "disable");
        s_i2s_on = false;
    }
    if (hz != s_rate) {
        i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(hz);
        ESP_RETURN_ON_ERROR(i2s_channel_reconfig_std_clock(s_tx, &clk), TAG, "reconfig clock");
        s_rate = hz;
    }
    return ESP_OK;
}

static uint32_t dma_tail_us(void)
{
    return (DMA_DESC_NUM * DMA_FRAME_NUM * 1000000ULL + s_rate - 1) / s_rate;
}

static esp_err_t drain_audio_output(void)
{
    if (!s_i2s_on) {
        return ESP_OK;
    }
    int64_t drain_until = s_last_pcm_write_us + dma_tail_us();
    while (esp_timer_get_time() < drain_until) {
        vTaskDelay(1);
    }
    esp_err_t err = i2s_channel_disable(s_tx);
    if (err == ESP_OK) {
        s_i2s_on = false;
    }
    return err;
}

static int ramp_gain(int gain, int target, int step)
{
    int delta = target - gain;
    if (delta > step)  return gain + step;
    if (delta < -step) return gain - step;
    return target;
}

/* Smooth volume changes before sending the stereo samples to the I2S DMA ring. */
static esp_err_t write_pcm(const int16_t *pcm, int frames, int ch)
{
    static int16_t out[MAX_PCM_FRAMES * 2];
    if (frames <= 0 || frames > MAX_PCM_FRAMES || (ch != 1 && ch != 2)) {
        return ESP_ERR_INVALID_ARG;
    }

    mp3_volume_state_t volume = mp3_player_get_volume_state();
    const int target = volume.muted ? 0 : (volume.percent * GAIN_FULL_SCALE) / 100;
    const int step = GAIN_FULL_SCALE * 1000 / (s_rate * GAIN_RAMP_MS);
    int gain = s_pcm_gain;
    for (int i = 0; i < frames; i++) {
        gain = ramp_gain(gain, target, step);
        int16_t l = pcm[i * ch];
        int16_t r = (ch == 2) ? pcm[i * ch + 1] : l;
        out[2 * i]     = (int16_t)((l * gain) / GAIN_FULL_SCALE);
        out[2 * i + 1] = (int16_t)((r * gain) / GAIN_FULL_SCALE);
    }

    const size_t bytes = (size_t)frames * 4;
    size_t off = 0;
    if (!s_i2s_on && !s_stop) {
        /* Put audio in the first descriptor before starting the clocks. */
        ESP_RETURN_ON_ERROR(i2s_channel_preload_data(s_tx, out, bytes, &off), TAG, "Preload audio");
        ESP_RETURN_ON_ERROR(i2s_channel_enable(s_tx), TAG, "Enable audio output");
        s_i2s_on = true;
        if (off) {
            s_last_pcm_write_us = esp_timer_get_time();
        }
    }
    while (off < bytes && !s_stop) {
        size_t written = 0;
        /* Blocks while the DMA ring is full: this paces the decoder to real time. */
        esp_err_t err = i2s_channel_write(s_tx, (uint8_t *)out + off, bytes - off, &written,
                                          I2S_WRITE_TIMEOUT_MS);
        if (written) {
            s_last_pcm_write_us = esp_timer_get_time();
        }
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            return err;
        }
        if (!written) {
            return ESP_ERR_TIMEOUT;
        }
        off += written;
    }
    s_pcm_gain = gain;
    return ESP_OK;
}

/* ------------------------------------------------------------------ */
/* Reader task (core 0): file or HTTPS -> read-ahead stream buffer    */
/* ------------------------------------------------------------------ */

static esp_err_t open_https(play_ctx_t *c, const char *url, uint32_t offset,
                            const char *etag, bool resume);
static void ctx_release(play_ctx_t *c);

static esp_err_t open_initial_stream(play_ctx_t *c)
{
    esp_err_t err = open_https(c, c->url, c->initial_offset, c->initial_etag, false);
    if (err != ESP_ERR_HTTP_CONNECT || c->stop) {
        return err;
    }

    esp_http_client_cleanup(c->http);
    c->http = NULL;
    TickType_t start = xTaskGetTickCount();
    do {
        vTaskDelay(pdMS_TO_TICKS(HTTP_RETRY_DELAY_MS));
    } while (!c->stop && !wifi_connection_is_ready() &&
             xTaskGetTickCount() - start < pdMS_TO_TICKS(HTTP_RECONNECT_MS));
    return c->stop ? err : open_https(c, c->url, c->initial_offset, c->initial_etag, false);
}

static bool resume_https(play_ctx_t *c)
{
    if (c->http_next_byte == 0 || c->http_next_byte > UINT32_MAX || c->http_etag[0] != '"') {
        return false;
    }
    char etag[sizeof(c->http_etag)];
    strcpy(etag, c->http_etag);
    esp_http_client_cleanup(c->http);
    c->http = NULL;
    TickType_t start = xTaskGetTickCount();
    while (!s_stop && !c->stop &&
           xTaskGetTickCount() - start < pdMS_TO_TICKS(HTTP_RECONNECT_MS)) {
        if (wifi_connection_is_ready()) {
            if (open_https(c, c->url, (uint32_t)c->http_next_byte, etag, true) == ESP_OK) {
                return true;
            }
            if (c->http) {
                esp_http_client_cleanup(c->http);
                c->http = NULL;
            }
            vTaskDelay(pdMS_TO_TICKS(HTTP_RETRY_DELAY_MS));
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    return false;
}

static int read_source(play_ctx_t *c, int chunk_bytes)
{
    if (c->usb_slot) {
        return usb_library_read(c->usb_slot, (uint32_t)c->http_next_byte, c->chunk, &s_stop);
    }
    if (!c->http) {
        return (int)read(c->fd, c->chunk, chunk_bytes);
    }
    int count = esp_http_client_read(c->http, (char *)c->chunk, chunk_bytes);
    if (count == 0 && !esp_http_client_is_complete_data_received(c->http)) {
        return -1;
    }
    return count;
}

static void reader_task(void *arg)
{
    play_ctx_t *c = arg;
    const int chunk_bytes = c->url ? HTTP_READ_CHUNK_BYTES
                                  : c->usb_slot ? USB_LIBRARY_BLOCK_SIZE : READ_CHUNK_BYTES;
    int64_t stalled_at_us = 0;
    bool resumed_without_data = false;
    TickType_t last_usb_poll = xTaskGetTickCount();
    bool owns_https = false;

    if (c->url) {
        /* A stopped decoder can release I2S while its HTTPS call returns. */
        while (!c->stop && !s_stop) {
            bool available = false;
            if (atomic_compare_exchange_strong(&s_https_reader_busy, &available, true)) {
                owns_https = true;
                break;
            }
            vTaskDelay(1);
        }
        if (owns_https && !c->stop && !s_stop && open_initial_stream(c) != ESP_OK) {
            c->read_error = true;
            c->eof = true;
        }
    }

    while (!c->stop && !s_stop && !c->read_error) {
        TickType_t now = xTaskGetTickCount();
        if (c->usb_slot && now - last_usb_poll >= pdMS_TO_TICKS(USB_CATALOG_POLL_MS) &&
            (c->eof || xStreamBufferBytesAvailable(c->sb) >= USB_REFILL_BYTES)) {
            last_usb_poll = now;
            usb_library_refresh_active(&s_stop);
        }
        if (c->eof) {
            /* Even with the full track already buffered, USB can still refresh while paused. */
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (xStreamBufferSpacesAvailable(c->sb) >= (size_t)chunk_bytes) {
            int n = read_source(c, chunk_bytes);
            if (c->stop || s_stop) {
                break;
            }
            if (n > 0) {
                /* Space was checked above and only we add data, so this never blocks. */
                xStreamBufferSend(c->sb, c->chunk, (size_t)n, 0);
                c->http_next_byte += (unsigned)n;
                stalled_at_us = 0;
                resumed_without_data = false;
                continue;
            }
            if (n == -ESP_ERR_HTTP_EAGAIN && wifi_connection_is_ready()) {
                int64_t now_us = esp_timer_get_time();
                stalled_at_us = stalled_at_us ? stalled_at_us : now_us;
                if (now_us - stalled_at_us < HTTP_STALL_MS * 1000LL) {
                    continue;
                }
            }
            if (c->usb_slot && n == USB_LIBRARY_READ_RETRY) {
                int64_t now_us = esp_timer_get_time();
                stalled_at_us = stalled_at_us ? stalled_at_us : now_us;
                if (now_us - stalled_at_us < USB_RECONNECT_MS * 1000LL) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                    continue;
                }
            }
            if (n < 0 && c->http && !resumed_without_data && resume_https(c)) {
                resumed_without_data = true;
                stalled_at_us = 0;
                continue;
            }
            if (n < 0 && !c->stop && !s_stop) {
                c->read_error = true;
                ESP_LOGE(TAG, "%s read failed (%d)", c->url ? "HTTPS" : c->usb_slot ? "USB" : "File", n);
            }
            c->eof = true;
            if (c->usb_slot && n == 0) {
                continue;
            }
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (owns_https) {
        if (c->http) {
            esp_http_client_cleanup(c->http);
            c->http = NULL;
        }
        s_https_reader_busy = false;
    }
    if (c->reader_done) {
        xSemaphoreGive(c->reader_done);
    }
    ctx_release(c);
    vTaskDelete(NULL);
}

/* ------------------------------------------------------------------ */
/* Decoder task (core 1): stream buffer -> PCM -> I2S                 */
/* ------------------------------------------------------------------ */

static inline bool drained(const play_ctx_t *c)
{
    return c->eof && xStreamBufferIsEmpty(c->sb);
}

/* Reads up to len bytes, waiting for the reader; returns the number of bytes obtained. */
static size_t stream_read_fully(play_ctx_t *c, uint8_t *dst, size_t len)
{
    size_t got = 0;
    const size_t refill_bytes = c->url ? HTTP_REFILL_BYTES : c->usb_slot ? USB_REFILL_BYTES : 0;
    while (got < len && !s_stop) {
        TickType_t wait = pdMS_TO_TICKS(s_i2s_on ? 50 : 20);
        size_t n = xStreamBufferReceive(c->sb, dst + got, len - got, wait);
        got += n;
        if (n == 0) {
            if (drained(c)) {
                break;
            }
            if (refill_bytes && s_i2s_on && !s_paused && !s_stop) {
                /* Wait for enough audio to avoid playing a burst after each slow packet. */
                s_buffering = true;
                while (!c->eof && !s_stop && !s_paused &&
                       xStreamBufferBytesAvailable(c->sb) < refill_bytes) {
                    vTaskDelay(pdMS_TO_TICKS(20));
                }
                s_buffering = false;
            }
        }
    }
    return got;
}

/* Skips an ID3v2 tag (cover art can be hundreds of KB). Leaves any bytes already read in `in`. */
static void skip_id3(play_ctx_t *c, uint8_t *in, size_t *have)
{
    *have = stream_read_fully(c, in, 10);
    if (*have < 10 || memcmp(in, "ID3", 3) != 0) {
        return;
    }

    uint32_t size = ((in[6] & 0x7F) << 21) | ((in[7] & 0x7F) << 14) |
                    ((in[8] & 0x7F) << 7)  |  (in[9] & 0x7F);
    if (in[3] == 4 && (in[5] & 0x10)) {
        size += 10;   /* footer present */
    }
    ESP_LOGI(TAG, "Skipping ID3v2 tag (%u bytes)", (unsigned)size);

    *have = 0;
    while (size > 0 && !s_stop) {
        size_t want = size > MP3_IN_BYTES ? MP3_IN_BYTES : size;
        size_t n = stream_read_fully(c, in, want);
        size -= n;
        if (n < want) {
            break;   /* end of file inside the tag */
        }
    }
}

static bool decode_loop(play_ctx_t *c)
{
    bool completed = false;
    mp3dec_t *dec = malloc(sizeof(*dec));
    uint8_t  *in  = malloc(MP3_IN_BYTES);
    int16_t  *pcm = malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    if (!dec || !in || !pcm) {
        ESP_LOGE(TAG, "out of memory for decoder buffers");
        goto out;
    }
    mp3dec_init(dec);

    size_t   have = 0;
    uint64_t elapsed_us = 0;
    uint32_t frame_count = 0;
    int64_t  t_sum = 0, t_max = 0;
    playback_snapshot_t pub = {.info.playback_id = c->playback_id};

    skip_id3(c, in, &have);

    while (!s_stop) {
        if (have < MP3_LOOKAHEAD_BYTES) {
            have += stream_read_fully(c, in + have, MP3_LOOKAHEAD_BYTES - have);
        }
        if (s_stop) {
            break;
        }
        if (have == 0) {
            if (drained(c)) {
                completed = elapsed_us > 0 && !c->read_error;
                break;
            }
            continue;
        }

        mp3dec_frame_info_t fi;
        int64_t t0 = esp_timer_get_time();
        int samples = mp3dec_decode_frame(dec, in, (int)have, pcm, &fi);
        int64_t dt = esp_timer_get_time() - t0;

        if (fi.frame_bytes == 0) {
            /* No complete frame in the window. */
            if (drained(c)) {
                completed = elapsed_us > 0 && !c->read_error;
                break;  /* Trailing metadata may follow the last audio frame. */
            }
            if (have >= MP3_LOOKAHEAD_BYTES) have = 0; /* No frame in a full window: resync. */
            continue;
        }

        have -= (size_t)fi.frame_bytes;
        memmove(in, in + fi.frame_bytes, have);

        if (samples <= 0 || fi.hz <= 0) {
            continue;   /* skipped junk or a frame that produced no audio */
        }

        frame_count++;

#if LOG_DECODE_TIMING
        t_sum += dt;
        if (dt > t_max) t_max = dt;
        if (frame_count % LOG_TIMING_FRAMES == 0) {
            int64_t budget_us = (int64_t)samples * 1000000 / fi.hz;
            int64_t avg_us = t_sum / LOG_TIMING_FRAMES;
            ESP_LOGI(TAG, "decode avg %lld us, max %lld us, budget %lld us/frame (avg load %lld%%)",
                     (long long)avg_us, (long long)t_max, (long long)budget_us,
                     (long long)(avg_us * 100 / budget_us));
            t_sum = 0;
            t_max = 0;
        }
#else
        (void)dt; (void)t_sum; (void)t_max;
#endif

        /* Keep this frame ready until playback resumes, without advancing the clock. */
        while (s_paused && !s_stop) {
            vTaskDelay(pdMS_TO_TICKS(PAUSE_POLL_MS));
        }
        if (s_stop) {
            break;
        }
        if (prepare_rate((uint32_t)fi.hz) != ESP_OK ||
            write_pcm(pcm, samples, fi.channels) != ESP_OK) {
            ESP_LOGE(TAG, "I2S output error, stopping");
            break;
        }
        if (s_stop) {
            break;
        }
        elapsed_us += (uint64_t)samples * 1000000ULL / (uint64_t)fi.hz;
        pub.info.sample_rate  = (uint32_t)fi.hz;
        pub.info.channels     = fi.channels;
        pub.info.bitrate_kbps = fi.bitrate_kbps;
        pub.queued_us = elapsed_us;
        pub.queued_at_us = s_last_pcm_write_us;
        uint32_t tail_us = dma_tail_us();
        pub.dma_tail_us = elapsed_us < tail_us ? (uint32_t)elapsed_us : tail_us;
        xQueueOverwrite(s_info_q, &pub);

        if (frame_count == 1) {
            ESP_LOGI(TAG, "First audio frame queued at %lld ms after boot",
                     (long long)(esp_timer_get_time() / 1000));
        }
    }

out:
    free(dec);
    free(in);
    free(pcm);
    return completed;
}

static void ctx_free(play_ctx_t *c)
{
    free(c->initial_etag);
    free(c->url);
    if (c->fd >= 0)   close(c->fd);
    if (c->chunk)     heap_caps_free(c->chunk);
    if (c->sb)        vStreamBufferDelete(c->sb);
    if (c->reader_done) vSemaphoreDelete(c->reader_done);
    free(c);
}

static void ctx_release(play_ctx_t *c)
{
    if (atomic_fetch_sub(&c->owners, 1) == 1) {
        ctx_free(c);
    }
}

static void decoder_task(void *arg)
{
    play_ctx_t *c = arg;
    s_pcm_gain = 0;
    bool completed = decode_loop(c);

    c->stop = true;
    esp_err_t err = drain_audio_output();
    if (c->reader_done) {
        xSemaphoreTake(c->reader_done, portMAX_DELAY);
    }
    if (err != ESP_OK) {
        completed = false;
        ESP_LOGE(TAG, "I2S shutdown failed: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "playback ended (decoder stack high-water mark: %u bytes free)",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    ctx_release(c);
    s_completed = completed && !s_stop;
    s_playing = false;
    vTaskDelete(NULL);
}

#if CONFIG_IDF_TARGET_ESP32S3
static bool bluetooth_read_exact(void *destination, size_t bytes, TickType_t timeout)
{
    uint8_t *buffer = destination;
    TickType_t start = xTaskGetTickCount();
    while (bytes && !s_stop) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout) return false;
        int received = uart_read_bytes(BLUETOOTH_UART, buffer, bytes, timeout - elapsed);
        if (received <= 0) return false;
        buffer += received;
        bytes -= (size_t)received;
    }
    return bytes == 0;
}

static bool bluetooth_read_frame(bluetooth_frame_t *header, int16_t *pcm)
{
    uint16_t sync = 0;
    uint8_t byte;
    TickType_t start = xTaskGetTickCount();
    while (xTaskGetTickCount() - start < pdMS_TO_TICKS(80) &&
           bluetooth_read_exact(&byte, 1, pdMS_TO_TICKS(30))) {
        sync = (sync >> 8) | ((uint16_t)byte << 8);
        if (sync == BLUETOOTH_FRAME_MAGIC) {
            header->magic = sync;
            if (!bluetooth_read_exact((uint8_t *)header + sizeof(sync),
                                      sizeof(*header) - sizeof(sync), pdMS_TO_TICKS(20))) return false;
            bool audio_rate = header->rate == 16000 || header->rate == 32000 ||
                              header->rate == 44100 || header->rate == 48000;
            if (header->frames > BLUETOOTH_MAX_FRAMES || header->paired > 1 ||
                (header->frames ? (!audio_rate || !header->paired) : header->rate != 0)) return false;
            if (!bluetooth_read_exact(pcm, bluetooth_pcm_bytes(header->frames), pdMS_TO_TICKS(25))) return false;
            return header->crc == bluetooth_frame_crc(header, pcm);
        }
    }
    return false;
}

#define BLUETOOTH_QUEUE_BLOCKS 12
#define BLUETOOTH_START_BLOCKS 6

typedef struct {
    uint16_t rate;
    uint16_t frames;
    bool discontinuity;
    int16_t pcm[BLUETOOTH_MAX_FRAMES * BLUETOOTH_CHANNELS];
} bluetooth_audio_block_t;

typedef struct {
    QueueHandle_t pcm_queue;
    SemaphoreHandle_t reader_done;
    atomic_bool stop;
    atomic_bool remote_streaming;
} bluetooth_playback_t;

static void bluetooth_uart_task(void *arg)
{
    bluetooth_playback_t *link = arg;
    bluetooth_audio_block_t block = {0};
    bool have_sequence = false;
    uint8_t last_sequence = 0;
    int64_t last_packet_us = esp_timer_get_time();

    while (!s_stop && !link->stop) {
        bluetooth_frame_t header;
        if (!bluetooth_read_frame(&header, block.pcm)) {
            if (esp_timer_get_time() - last_packet_us >= 450000) {
                s_bluetooth_is_paired = false;
                link->remote_streaming = false;
                have_sequence = false;
            }
            continue;
        }
        last_packet_us = esp_timer_get_time();
        if (!have_sequence || header.sequence != last_sequence) {
            if (header.frames) {
                block.rate = header.rate;
                block.frames = header.frames;
                block.discontinuity = have_sequence && header.sequence != (uint8_t)(last_sequence + 1);
                /* Acknowledge only when there is room to keep the verified packet. */
                if (xQueueSend(link->pcm_queue, &block, pdMS_TO_TICKS(20)) != pdPASS) {
                    continue;
                }
            }
            s_bluetooth_is_paired = header.paired;
            link->remote_streaming = header.frames != 0;
            last_sequence = header.sequence;
            have_sequence = true;
        }
        const uint8_t ack[] = {BLUETOOTH_ACK_MAGIC, header.sequence};
        uart_write_bytes(BLUETOOTH_UART, ack, sizeof(ack));
    }
    xSemaphoreGive(link->reader_done);
    vTaskDelete(NULL);
}

static void bluetooth_blend_gap(bluetooth_audio_block_t *block, const int16_t previous[2])
{
    /* Bridge missing packets with a short blend instead of a sharp waveform jump. */
    size_t length = block->rate / 500;
    if (length > block->frames) {
        length = block->frames;
    }
    for (size_t i = 0; i < length; ++i) {
        int weight = (int)i + 1;
        for (size_t ch = 0; ch < BLUETOOTH_CHANNELS; ++ch) {
            int16_t *sample = &block->pcm[i * BLUETOOTH_CHANNELS + ch];
            *sample = (int16_t)((previous[ch] * ((int)length - weight) + *sample * weight) /
                                (int)length);
        }
    }
}

static esp_err_t bluetooth_play_buffered(bluetooth_playback_t *link)
{
    bluetooth_audio_block_t block;
    static const int16_t silence[DMA_FRAME_NUM];
    bool primed = false;
    bool reported_audio = false;
    int16_t previous[BLUETOOTH_CHANNELS] = {0};
    unsigned underruns = 0;
    esp_err_t err = ESP_OK;

    while (!s_stop && err == ESP_OK) {
        if (!primed && link->remote_streaming &&
            uxQueueMessagesWaiting(link->pcm_queue) < BLUETOOTH_START_BLOCKS) {
            vTaskDelay(1);
            continue;
        }
        if (xQueueReceive(link->pcm_queue, &block, pdMS_TO_TICKS(20)) != pdPASS) {
            if (primed && link->remote_streaming &&
                esp_timer_get_time() - s_last_pcm_write_us < dma_tail_us() / 2) {
                /* Short UART gaps can still be covered by the speaker DMA queue. */
                continue;
            }
            if (primed && link->remote_streaming && ++underruns == 1) {
                ESP_LOGW(TAG, "Bluetooth playback needed to refill");
            }
            primed = false;
            s_bluetooth_has_audio = false;
            continue;
        }

        bool prime_output = !s_i2s_on || s_rate != block.rate || !primed;
        err = prepare_rate(block.rate);
        if (err == ESP_OK && prime_output) {
            err = write_pcm(silence, DMA_FRAME_NUM, 1);
            s_pcm_gain = 0;
        }
        if (err == ESP_OK) {
            if (primed && !prime_output && block.discontinuity) {
                bluetooth_blend_gap(&block, previous);
            }
            err = write_pcm(block.pcm, block.frames, BLUETOOTH_CHANNELS);
        }
        if (err == ESP_OK) {
            primed = true;
            s_bluetooth_has_audio = true;
            memcpy(previous, &block.pcm[(block.frames - 1) * BLUETOOTH_CHANNELS], sizeof(previous));
            if (!reported_audio) {
                ESP_LOGI(TAG, "Playing verified stereo Bluetooth PCM at %u Hz", (unsigned)block.rate);
                reported_audio = true;
            }
        }
    }
    return err;
}

static void bluetooth_audio_task(void *arg)
{
    (void)arg;
    bluetooth_playback_t link = {
        .pcm_queue = xQueueCreate(BLUETOOTH_QUEUE_BLOCKS, sizeof(bluetooth_audio_block_t)),
        .reader_done = xSemaphoreCreateBinary(),
    };
    bool reader_started = false;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (link.pcm_queue && link.reader_done && !s_stop) {
        err = bluetooth_uart_init(BLUETOOTH_S3_TX, BLUETOOTH_S3_RX, 4096);
        if (err == ESP_OK &&
            xTaskCreatePinnedToCore(bluetooth_uart_task, "bt_uart", READER_STACK_BYTES, &link,
                                   READER_PRIO, NULL, READER_CORE) == pdPASS) {
            reader_started = true;
            gpio_set_level(BLUETOOTH_S3_ENABLE, 1);
            ESP_LOGI(TAG, "Bluetooth In ready on UART (RX GPIO%d, TX GPIO%d)",
                     BLUETOOTH_S3_RX, BLUETOOTH_S3_TX);
            err = bluetooth_play_buffered(&link);
        } else if (err == ESP_OK) {
            err = ESP_ERR_NO_MEM;
        }
    }
    gpio_set_level(BLUETOOTH_S3_ENABLE, 0);
    esp_err_t output_err = drain_audio_output();
    if (reader_started) {
        link.stop = true;
        xSemaphoreTake(link.reader_done, portMAX_DELAY);
    }
    if (uart_is_driver_installed(BLUETOOTH_UART)) {
        uart_driver_delete(BLUETOOTH_UART);
    }
    gpio_reset_pin(BLUETOOTH_S3_TX);
    gpio_reset_pin(BLUETOOTH_S3_RX);
    if (link.pcm_queue) vQueueDelete(link.pcm_queue);
    if (link.reader_done) vSemaphoreDelete(link.reader_done);
    s_bluetooth_has_audio = false;
    s_bluetooth_is_paired = false;
    if (err != ESP_OK || output_err != ESP_OK) {
        ESP_LOGE(TAG, "Bluetooth In stopped: %s", esp_err_to_name(err != ESP_OK ? err : output_err));
    }
    s_playing = false;
    vTaskDelete(NULL);
}
#endif

esp_err_t mp3_player_start_bluetooth(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    if (!s_bluetooth_enable_ready || s_playing) {
        return ESP_ERR_INVALID_STATE;
    }
    s_stop = false;
    s_completed = false;
    s_paused = false;
    s_buffering = false;
    xQueueReset(s_info_q);
    s_playing = true;
    if (xTaskCreatePinnedToCore(bluetooth_audio_task, "bluetooth_in", 8192, NULL,
                               DECODER_PRIO, NULL, DECODER_CORE) != pdPASS) {
        s_playing = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool mp3_player_bluetooth_active(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    return s_bluetooth_has_audio;
#else
    return false;
#endif
}

bool mp3_player_bluetooth_paired(void)
{
#if CONFIG_IDF_TARGET_ESP32S3
    return s_bluetooth_is_paired;
#else
    return false;
#endif
}

/* ------------------------------------------------------------------ */

static esp_err_t on_http_header(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER || !event->header_key || !event->header_value) {
        return ESP_OK;
    }
    play_ctx_t *c = event->user_data;
    if (strcasecmp(event->header_key, "ETag") == 0 &&
        strlen(event->header_value) < sizeof(c->http_etag)) {
        strcpy(c->http_etag, event->header_value);
    } else if (strcasecmp(event->header_key, "Content-Range") == 0 &&
               strncmp(event->header_value, "bytes ", 6) == 0) {
        const char *value = event->header_value + 6;
        char *end;
        unsigned long long start = strtoull(value, &end, 10);
        if (end != value && *end == '-' && start <= UINT32_MAX) {
            c->http_range_start = (int64_t)start;
        }
    }
    return ESP_OK;
}

static esp_err_t open_https(play_ctx_t *c, const char *url, uint32_t offset,
                            const char *etag, bool resume)
{
    c->http_range_start = -1;
    c->http_etag[0] = '\0';
    esp_http_client_config_t config = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = resume ? HTTP_RESUME_TIMEOUT_MS : HTTP_TIMEOUT_MS,
        .event_handler = on_http_header,
        .user_data = c,
    };
    c->http = esp_http_client_init(&config);
    ESP_RETURN_ON_FALSE(c->http, ESP_ERR_NO_MEM, TAG, "Create HTTPS client");
    if (offset) {
        char range[24];
        snprintf(range, sizeof(range), "bytes=%lu-", (unsigned long)offset);
        ESP_RETURN_ON_ERROR(esp_http_client_set_header(c->http, "Range", range), TAG, "Set range");
        ESP_RETURN_ON_ERROR(esp_http_client_set_header(c->http, "If-Range", etag), TAG, "Set file version");
    }
    ESP_RETURN_ON_ERROR(esp_http_client_open(c->http, 0), TAG, "Open HTTPS stream");
    int64_t length = esp_http_client_fetch_headers(c->http);
    int status = esp_http_client_get_status_code(c->http);
    bool requested_range = offset && status == 206 && c->http_range_start == offset;
    bool valid_body = length > 0 || (length == 0 && esp_http_client_is_chunked_response(c->http));
    bool valid_response = resume ? (requested_range && strcmp(etag, c->http_etag) == 0)
                                 : (status == 200 || requested_range);
    ESP_RETURN_ON_FALSE(valid_body && valid_response, ESP_ERR_INVALID_RESPONSE,
                        TAG, "HTTPS response %d (body length %lld)", status, (long long)length);
    ESP_RETURN_ON_ERROR(esp_http_client_set_timeout_ms(c->http, HTTP_READ_TIMEOUT_MS),
                        TAG, "Set HTTPS read timeout");
    c->http_next_byte = requested_range ? offset : 0;
    ESP_LOGI(TAG, "HTTPS stream accepted (HTTP %d)", status);
    if (resume) {
        ESP_LOGI(TAG, "Resumed HTTPS stream at byte %lu", (unsigned long)offset);
    } else if (requested_range) {
        ESP_LOGI(TAG, "Skipped %lu metadata bytes on the server", (unsigned long)offset);
    }
    return ESP_OK;
}

static esp_err_t start_playback(const char *location, bool use_https, uint32_t offset,
                                const char *etag, unsigned usb_slot)
{
    if (!s_tx || !s_info_q) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_playing) {
        return ESP_ERR_INVALID_STATE;
    }

    play_ctx_t *c = calloc(1, sizeof(*c));
    if (!c) {
        return ESP_ERR_NO_MEM;
    }
    c->fd = -1;
    c->usb_slot = usb_slot;
    c->playback_id = ++s_next_playback_id;
    atomic_init(&c->eof, false);
    atomic_init(&c->read_error, false);
    atomic_init(&c->stop, false);
    if (use_https) {
        c->url = strdup(location);
        c->initial_offset = offset;
        c->initial_etag = offset ? strdup(etag) : NULL;
        if (!c->url || (offset && !c->initial_etag)) {
            ctx_free(c);
            return ESP_ERR_NO_MEM;
        }
    } else if (!usb_slot) {
        c->fd = open(location, O_RDONLY);
        if (c->fd < 0) {
            ESP_LOGE(TAG, "open(%s) failed", location);
            ctx_free(c);
            return ESP_ERR_NOT_FOUND;
        }
    }

    c->chunk       = use_https ? malloc(HTTP_READ_CHUNK_BYTES)
                               : usb_slot ? malloc(USB_LIBRARY_BLOCK_SIZE)
                                          : heap_caps_malloc(READ_CHUNK_BYTES, MALLOC_CAP_DMA);
    if (use_https && heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >=
                    HTTP_EXTRA_READ_AHEAD_BYTES + HTTP_HEAP_RESERVE_BYTES) {
        c->sb = xStreamBufferCreate(HTTP_EXTRA_READ_AHEAD_BYTES, 1);
    }
    if (!c->sb) {
        size_t read_ahead = use_https ? HTTP_READ_AHEAD_BYTES :
                            usb_slot ? USB_READ_AHEAD_BYTES : FLASH_READ_AHEAD_BYTES;
        c->sb = xStreamBufferCreate(read_ahead, 1);
    }
    if (!use_https) {
        c->reader_done = xSemaphoreCreateBinary();
    }
    if (!c->chunk || !c->sb || (!use_https && !c->reader_done)) {
        ctx_free(c);
        return ESP_ERR_NO_MEM;
    }

    atomic_init(&c->owners, 2);
    s_stop = false;
    s_completed = false;
    s_paused = false;
    s_buffering = false;
    xQueueReset(s_info_q);
    s_playing = true;

    size_t reader_stack = use_https ? HTTP_READER_STACK_BYTES : READER_STACK_BYTES;
    if (xTaskCreatePinnedToCore(reader_task, "mp3_reader", reader_stack, c,
                                READER_PRIO, NULL, READER_CORE) != pdPASS) {
        s_playing = false;
        ctx_free(c);
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(decoder_task, "mp3_decoder", DECODER_STACK_BYTES, c,
                                DECODER_PRIO, NULL, DECODER_CORE) != pdPASS) {
        c->stop = true;
        if (c->reader_done) {
            xSemaphoreTake(c->reader_done, portMAX_DELAY);
        }
        ctx_release(c);
        s_playing = false;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "playing %s", location);
    return ESP_OK;
}

esp_err_t mp3_player_start(const char *path)
{
    ESP_RETURN_ON_FALSE(path && path[0], ESP_ERR_INVALID_ARG, TAG, "Missing file path");
    return start_playback(path, false, 0, NULL, 0);
}

esp_err_t mp3_player_start_usb(unsigned slot)
{
    ESP_RETURN_ON_FALSE(slot > 0, ESP_ERR_INVALID_ARG, TAG, "Missing USB track slot");
    return start_playback("USB library", false, 0, NULL, slot);
}

esp_err_t mp3_player_start_url(const char *url)
{
    return mp3_player_start_url_at(url, 0, NULL);
}

esp_err_t mp3_player_start_url_at(const char *url, uint32_t offset, const char *etag)
{
    ESP_RETURN_ON_FALSE(url && strncmp(url, "https://", 8) == 0,
                        ESP_ERR_INVALID_ARG, TAG, "An HTTPS URL is required");
    ESP_RETURN_ON_FALSE(!offset || (etag && etag[0] == '"'),
                        ESP_ERR_INVALID_ARG, TAG, "A strong ETag is required for a byte offset");
    return start_playback(url, true, offset, etag, 0);
}
