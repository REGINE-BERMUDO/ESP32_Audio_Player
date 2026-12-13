#include "bluetooth_link.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "esp_a2dp_api.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_bt_main.h"
#include "esp_gap_bt_api.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#define INPUT_FRAMES 256
#define PCM_BUFFER_BYTES (32 * 1024)
#define PCM_PREROLL_BYTES (4 * 1024)
#define PCM_TARGET_BYTES (6 * 1024)
#define PCM_TRIM_DEADBAND_BYTES (2 * 1024)
#define MAX_RATE_TRIM_HZ 120

typedef struct {
    bool connected;
    esp_bd_addr_t address;
} bluetooth_peer_t;

typedef struct {
    uint32_t phase;
    int16_t previous[2];
    bool have_previous;
} pcm_resampler_t;

static const char *TAG = "BluetoothReceiver";
static StreamBufferHandle_t s_pcm;
static QueueHandle_t s_peer;
static atomic_bool s_enabled;
static atomic_bool s_paired;
static atomic_bool s_streaming;
static atomic_uint s_dropped_pcm_blocks;
/* Packed so the audio task reads a rate and its matching channel count together. */
static atomic_uint s_format = (44100u << 2) | 2u;

static void on_gap_event(esp_bt_gap_cb_event_t event, esp_bt_gap_cb_param_t *param)
{
    if (event == ESP_BT_GAP_CFM_REQ_EVT) {
        esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, s_enabled);
    }
}

static void on_a2dp_event(esp_a2d_cb_event_t event, esp_a2d_cb_param_t *param)
{
    switch (event) {
    case ESP_A2D_CONNECTION_STATE_EVT: {
        bool connected = param->conn_stat.state == ESP_A2D_CONNECTION_STATE_CONNECTED;
        s_paired = connected;
        bluetooth_peer_t peer = {.connected = connected};
        memcpy(peer.address, param->conn_stat.remote_bda, sizeof(peer.address));
        xQueueOverwrite(s_peer, &peer);
        if (!connected) {
            s_streaming = false;
        }
        ESP_LOGI(TAG, "Phone connection state: %d", (int)param->conn_stat.state);
        break;
    }
    case ESP_A2D_AUDIO_STATE_EVT:
        s_streaming = param->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED;
        ESP_LOGI(TAG, "Phone audio %s", s_streaming ? "started" : "stopped");
        break;
    case ESP_A2D_AUDIO_CFG_EVT: {
        const esp_a2d_cie_sbc_t *sbc = &param->audio_cfg.mcc.cie.sbc_info;
        uint32_t rate = 16000;
        if (sbc->samp_freq & ESP_A2D_SBC_CIE_SF_48K) {
            rate = 48000;
        } else if (sbc->samp_freq & ESP_A2D_SBC_CIE_SF_44K) {
            rate = 44100;
        } else if (sbc->samp_freq & ESP_A2D_SBC_CIE_SF_32K) {
            rate = 32000;
        }
        unsigned channels = (sbc->ch_mode & ESP_A2D_SBC_CIE_CH_MODE_MONO) ? 1 : 2;
        s_format = (rate << 2) | channels;
        ESP_LOGI(TAG, "SBC: %lu Hz, %u channel(s)", (unsigned long)rate, channels);
        break;
    }
    default:
        break;
    }
}

static void on_pcm(const uint8_t *data, uint32_t size)
{
    /* Keep the Bluetooth callback nonblocking and preserve whole PCM frames. */
    size_t frame_bytes = (s_format & 3u) * sizeof(int16_t);
    if (s_enabled && s_streaming) {
        if (size % frame_bytes || xStreamBufferSpacesAvailable(s_pcm) < size) {
            atomic_fetch_add(&s_dropped_pcm_blocks, 1);
        } else {
            xStreamBufferSend(s_pcm, data, size, 0);
        }
    }
}

static int trim_for_queue(size_t queued)
{
    int error = (int)PCM_TARGET_BYTES - (int)queued;
    if (error > PCM_TRIM_DEADBAND_BYTES) {
        error -= PCM_TRIM_DEADBAND_BYTES;
    } else if (error < -PCM_TRIM_DEADBAND_BYTES) {
        error += PCM_TRIM_DEADBAND_BYTES;
    } else {
        return 0;
    }
    int trim = error / 24;
    if (trim > MAX_RATE_TRIM_HZ) return MAX_RATE_TRIM_HZ;
    if (trim < -MAX_RATE_TRIM_HZ) return -MAX_RATE_TRIM_HZ;
    return trim;
}

static size_t resample(pcm_resampler_t *state, const int16_t *input, size_t frames,
                       unsigned channels, uint32_t rate, uint32_t output_rate, int16_t *output)
{
    if (frames == 0) return 0;
    if (rate == output_rate) {
        /* At the nominal clock rate preserve decoded samples exactly. */
        if (channels == 2) {
            memcpy(output, input, bluetooth_pcm_bytes(frames));
        } else {
            for (size_t i = 0; i < frames; ++i) {
                output[2 * i] = output[2 * i + 1] = input[i];
            }
        }
        memcpy(state->previous, output + (frames - 1) * 2, sizeof(state->previous));
        state->have_previous = true;
        state->phase = 0;
        return frames;
    }
    size_t produced = 0;
    for (size_t i = 0; i < frames; ++i) {
        const int16_t left = input[i * channels];
        const int16_t right = channels == 2 ? input[i * channels + 1] : left;
        if (!state->have_previous) {
            state->previous[0] = left;
            state->previous[1] = right;
            state->have_previous = true;
        }
        state->phase += output_rate;
        while (state->phase >= rate) {
            state->phase -= rate;
            uint32_t fraction = output_rate - state->phase;
            int32_t l = state->previous[0] + (int32_t)(((int64_t)left - state->previous[0]) *
                        fraction / output_rate);
            int32_t r = state->previous[1] + (int32_t)(((int64_t)right - state->previous[1]) *
                        fraction / output_rate);
            output[2 * produced] = (int16_t)l;
            output[2 * produced + 1] = (int16_t)r;
            ++produced;
        }
        state->previous[0] = left;
        state->previous[1] = right;
    }
    return produced;
}

static void update_discovery(bool enabled)
{
    s_enabled = enabled;
    esp_err_t err = esp_bt_gap_set_scan_mode(
        enabled ? ESP_BT_CONNECTABLE : ESP_BT_NON_CONNECTABLE,
        enabled ? ESP_BT_GENERAL_DISCOVERABLE : ESP_BT_NON_DISCOVERABLE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not update discovery: %s", esp_err_to_name(err));
    }
    if (!enabled) {
        bluetooth_peer_t peer;
        if (xQueuePeek(s_peer, &peer, 0) == pdTRUE && peer.connected) {
            esp_a2d_sink_disconnect(peer.address);
        }
    }
}

static bool send_frame(uint8_t sequence, bool paired, uint16_t rate,
                       const int16_t *pcm, uint16_t frames)
{
    bluetooth_frame_t header = {
        .magic = BLUETOOTH_FRAME_MAGIC, .frames = frames, .rate = rate,
        .paired = paired, .sequence = sequence,
    };
    header.crc = bluetooth_frame_crc(&header, pcm);
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (!gpio_get_level(BLUETOOTH_RECEIVER_ENABLE)) return false;
        if (uart_write_bytes(BLUETOOTH_UART, &header, sizeof(header)) != sizeof(header)) return false;
        size_t payload_bytes = bluetooth_pcm_bytes(frames);
        if (payload_bytes &&
            uart_write_bytes(BLUETOOTH_UART, pcm, payload_bytes) != (int)payload_bytes) return false;
        uint8_t ack[2];
        if (uart_read_bytes(BLUETOOTH_UART, ack, sizeof(ack), pdMS_TO_TICKS(40)) == sizeof(ack) &&
            ack[0] == BLUETOOTH_ACK_MAGIC && ack[1] == sequence) {
            return true;
        }
        uart_flush_input(BLUETOOTH_UART);
    }
    return false;
}

static void output_task(void *arg)
{
    (void)arg;
    static int16_t input[INPUT_FRAMES * 2];
    static int16_t output[BLUETOOTH_MAX_FRAMES * BLUETOOTH_CHANNELS];
    pcm_resampler_t state = {0};
    uint8_t sequence = 0;
    unsigned last_format = 0;
    bool primed = false;
    bool reported_audio = false;
    bool reported_error = false;
    int rate_trim = 0;
    TickType_t last_status = 0;
    TickType_t last_diagnostics = 0;

    for (;;) {
        bool enabled = gpio_get_level(BLUETOOTH_RECEIVER_ENABLE);
        if (enabled != s_enabled) {
            uart_flush_input(BLUETOOTH_UART);
            update_discovery(enabled);
            last_status = xTaskGetTickCount() - pdMS_TO_TICKS(100);
        }
        if (!enabled || !s_streaming) {
            xStreamBufferReset(s_pcm);
            primed = false;
            last_format = 0;
            if (!enabled) {
                reported_audio = reported_error = false;
            }
        }
        if (!enabled) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        TickType_t now = xTaskGetTickCount();
        if (now - last_diagnostics >= pdMS_TO_TICKS(2000)) {
            last_diagnostics = now;
            unsigned dropped = atomic_exchange(&s_dropped_pcm_blocks, 0);
            if (dropped) {
                ESP_LOGW(TAG, "Dropped %u decoded PCM block(s) before UART", dropped);
            }
        }

        unsigned format = s_format;
        unsigned channels = format & 3u;
        uint16_t rate = format >> 2;
        size_t frame_bytes = channels * sizeof(int16_t);
        size_t queued = xStreamBufferBytesAvailable(s_pcm);
        if (!s_streaming || (!primed && queued < PCM_PREROLL_BYTES)) {
            if (now - last_status >= pdMS_TO_TICKS(100)) {
                last_status = now;
                if (send_frame(++sequence, s_paired, 0, NULL, 0)) {
                    reported_error = false;
                } else if (!reported_error) {
                    ESP_LOGW(TAG, "No acknowledgement from the S3");
                    reported_error = true;
                }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        size_t bytes = xStreamBufferReceive(s_pcm, input, INPUT_FRAMES * frame_bytes,
                                           pdMS_TO_TICKS(30));
        if (!bytes) {
            primed = false;
            last_format = 0;
            continue;
        }
        if (format != last_format) {
            state = (pcm_resampler_t){0};
            last_format = format;
            rate_trim = 0;
        }
        /* The sample clock stays at the phone rate. Only trim small clock differences. */
        int target_trim = trim_for_queue(queued);
        if (rate_trim < target_trim) ++rate_trim;
        if (rate_trim > target_trim) --rate_trim;
        size_t frames = resample(&state, input, bytes / frame_bytes, channels, rate,
                                 (uint32_t)((int)rate + rate_trim), output);
        if (!frames) continue;
        if (send_frame(++sequence, s_paired, rate, output, (uint16_t)frames)) {
            if (!reported_audio) {
                ESP_LOGI(TAG, "S3 acknowledged phone audio at %u Hz", rate);
                reported_audio = true;
            }
            reported_error = false;
            primed = true;
        } else {
            if (!reported_error) {
                ESP_LOGW(TAG, "Audio packet was not acknowledged by the S3");
                reported_error = true;
            }
            primed = false;
        }
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    const gpio_config_t gate = {
        .pin_bit_mask = UINT64_C(1) << BLUETOOTH_RECEIVER_ENABLE,
        .mode = GPIO_MODE_INPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&gate));
    ESP_ERROR_CHECK(bluetooth_uart_init(BLUETOOTH_RECEIVER_TX, BLUETOOTH_RECEIVER_RX, 512));
    s_pcm = xStreamBufferCreate(PCM_BUFFER_BYTES, 512);
    s_peer = xQueueCreate(1, sizeof(bluetooth_peer_t));
    ESP_ERROR_CHECK(s_pcm && s_peer ? ESP_OK : ESP_ERR_NO_MEM);

    ESP_ERROR_CHECK(esp_bt_controller_mem_release(ESP_BT_MODE_BLE));
    esp_bt_controller_config_t controller = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_bt_controller_init(&controller));
    ESP_ERROR_CHECK(esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
    ESP_ERROR_CHECK(esp_bluedroid_init());
    ESP_ERROR_CHECK(esp_bluedroid_enable());
    ESP_ERROR_CHECK(esp_bt_gap_register_callback(on_gap_event));
    ESP_ERROR_CHECK(esp_bt_gap_set_device_name("Pocket Player"));
    esp_bt_io_cap_t capability = ESP_BT_IO_CAP_NONE;
    ESP_ERROR_CHECK(esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &capability, sizeof(capability)));
    ESP_ERROR_CHECK(esp_a2d_register_callback(on_a2dp_event));
    ESP_ERROR_CHECK(esp_a2d_sink_init());
    ESP_ERROR_CHECK(esp_a2d_sink_register_data_callback(on_pcm));
    ESP_ERROR_CHECK(xTaskCreate(output_task, "bt_audio", 4096, NULL, 5, NULL) == pdPASS ?
                    ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "Ready. Select Bluetooth In on the S3 to enable pairing.");
}
