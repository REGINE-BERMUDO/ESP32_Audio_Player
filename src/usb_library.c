#include "usb_library.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3
#include <stdbool.h>
#include <stdatomic.h>
#include "driver/usb_serial_jtag.h"
#include "esp_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Packet integers are little-endian. Keep these layouts in sync with usb_library.py. */
typedef struct {
    char magic[4];
    uint32_t sequence;
    uint32_t slot;
    uint32_t offset;
} usb_request_t;

typedef struct {
    uint32_t sequence;
    uint16_t status;
    uint16_t size;
    uint32_t crc;
} usb_reply_t;

_Static_assert(sizeof(usb_request_t) == 16 && sizeof(usb_reply_t) == 12, "USB packet layout");

static uint32_t s_sequence;
static atomic_int s_status = USB_LIBRARY_UNAVAILABLE;

usb_library_status_t usb_library_status(void)
{
    usb_library_status_t status = s_status;
    if (status == USB_LIBRARY_UNAVAILABLE) {
        return status;
    }
    if (!usb_serial_jtag_is_connected()) {
        return USB_LIBRARY_WAIT_CABLE;
    }
    return status == USB_LIBRARY_WAIT_CABLE ? USB_LIBRARY_WAIT_BRIDGE : status;
}

esp_err_t usb_library_init(void)
{
    usb_serial_jtag_driver_config_t config = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    config.rx_buffer_size = 2 * USB_LIBRARY_BLOCK_SIZE;
    esp_err_t err = usb_serial_jtag_driver_install(&config);
    if (err == ESP_OK) {
        s_status = USB_LIBRARY_WAIT_CABLE;
    }
    return err;
}

static bool read_exact(void *destination, size_t size, TickType_t start, TickType_t timeout)
{
    uint8_t *position = destination;
    while (size > 0) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout) {
            return false;
        }
        int count = usb_serial_jtag_read_bytes(position, size, timeout - elapsed);
        if (count <= 0) {
            return false;
        }
        position += count;
        size -= (size_t)count;
    }
    return true;
}

static int exchange(unsigned slot, uint32_t offset, uint8_t *buffer, size_t capacity)
{
    usb_library_status_t status = usb_library_status();
    if (status == USB_LIBRARY_UNAVAILABLE || status == USB_LIBRARY_WAIT_CABLE) {
        s_status = status;
        return -1;
    }
    const TickType_t timeout = pdMS_TO_TICKS(slot == 0 ? 150 : 250);
    const usb_request_t request = { {'P', 'P', 'L', 'Q'}, ++s_sequence, slot, offset };
    if (usb_serial_jtag_write_bytes(&request, sizeof(request), timeout) != (int)sizeof(request)) {
        s_status = USB_LIBRARY_WAIT_BRIDGE;
        return -1;
    }

    const TickType_t start = xTaskGetTickCount();
    uint32_t magic = 0;
    const uint32_t reply_magic = UINT32_C(0x50504c52); /* PPLR in byte order */
    uint8_t byte;
    while (read_exact(&byte, 1, start, timeout)) {
        magic = (magic << 8) | byte;
        if (magic != reply_magic) {
            continue;
        }
        magic = 0;
        usb_reply_t reply;
        if (!read_exact(&reply, sizeof(reply), start, timeout)) {
            break;
        }
        if (reply.sequence != request.sequence || reply.size > capacity) {
            continue;
        }
        if (!read_exact(buffer, reply.size, start, timeout)) {
            break;
        }
        if (reply.crc == esp_crc32_le(0, buffer, reply.size)) {
            return reply.status == 0 ? reply.size : -1;
        }
    }
    s_status = USB_LIBRARY_WAIT_BRIDGE;
    return -1;
}

uint32_t usb_library_scan(void)
{
    uint8_t tracks = 0;
    if (exchange(0, 0, &tracks, sizeof(tracks)) != 1) {
        return 0;
    }
    s_status = tracks ? USB_LIBRARY_READY : USB_LIBRARY_EMPTY;
    return tracks;
}

int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer)
{
    int count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE);
    /* Retry the same position after a slow response or a damaged packet. */
    if (count < 0) {
        count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE);
    }
    if (count >= 0) {
        s_status = USB_LIBRARY_READY;
    }
    return count;
}
#else
esp_err_t usb_library_init(void) { return ESP_ERR_NOT_SUPPORTED; }
usb_library_status_t usb_library_status(void) { return USB_LIBRARY_UNAVAILABLE; }
uint32_t usb_library_scan(void) { return 0; }
int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer)
{
    (void)slot;
    (void)offset;
    (void)buffer;
    return -1;
}
#endif
