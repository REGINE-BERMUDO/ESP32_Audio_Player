#ifndef BLUETOOTH_LINK_H
#define BLUETOOTH_LINK_H

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_crc.h"
#include <stddef.h>

#define BLUETOOTH_UART UART_NUM_1
#define BLUETOOTH_BAUD 3000000
#define BLUETOOTH_S3_TX GPIO_NUM_7
#define BLUETOOTH_S3_RX GPIO_NUM_17
#define BLUETOOTH_S3_ENABLE GPIO_NUM_18
#define BLUETOOTH_RECEIVER_RX GPIO_NUM_32
#define BLUETOOTH_RECEIVER_TX GPIO_NUM_26
#define BLUETOOTH_RECEIVER_ENABLE GPIO_NUM_13

#define BLUETOOTH_MAX_FRAMES 258
#define BLUETOOTH_CHANNELS 2
#define BLUETOOTH_FRAME_MAGIC UINT16_C(0x5142)
#define BLUETOOTH_ACK_MAGIC UINT8_C(0xa7)

/* PCM frames carry interleaved stereo. A zero-frame packet reports the phone state. */
typedef struct {
    uint16_t magic;
    uint16_t frames;
    uint16_t rate;
    uint8_t paired;
    uint8_t sequence;
    uint32_t crc;
} bluetooth_frame_t;

_Static_assert(sizeof(bluetooth_frame_t) == 12, "Bluetooth wire layout");

static inline size_t bluetooth_pcm_bytes(size_t frames)
{
    return frames * BLUETOOTH_CHANNELS * sizeof(int16_t);
}

static inline uint32_t bluetooth_frame_crc(const bluetooth_frame_t *frame, const int16_t *pcm)
{
    uint32_t crc = esp_crc32_le(0, (const uint8_t *)frame, offsetof(bluetooth_frame_t, crc));
    return frame->frames ? esp_crc32_le(crc, (const uint8_t *)pcm, bluetooth_pcm_bytes(frame->frames)) : crc;
}

static inline esp_err_t bluetooth_uart_init(gpio_num_t tx, gpio_num_t rx, int rx_buffer)
{
    const uart_config_t options = {
        .baud_rate = BLUETOOTH_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_param_config(BLUETOOTH_UART, &options);
    if (err != ESP_OK) return err;
    err = uart_set_pin(BLUETOOTH_UART, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) return err;
    return uart_driver_install(BLUETOOTH_UART, rx_buffer, 0, 0, NULL, 0);
}

#endif
