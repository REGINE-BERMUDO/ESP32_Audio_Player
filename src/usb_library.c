#include "usb_library.h"
#include "player_playlist.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>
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
static atomic_uint s_tracks;
static bool s_live_catalog_supported;
enum { USB_EXCHANGE_FAILED = -1, USB_REQUEST_REJECTED = -2 };
static char s_titles[PLAYER_TRACK_LIMIT - PLAYER_NUMBERED_TRACKS][PLAYER_TITLE_BYTES];
static portMUX_TYPE s_catalog_lock = portMUX_INITIALIZER_UNLOCKED;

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
    /* A live catalog poll must yield quickly to the audio reader. */
    const TickType_t timeout = pdMS_TO_TICKS(slot != 0 ? 250 : offset == 2 ? 40 : 150);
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
        if (reply.size > USB_LIBRARY_BLOCK_SIZE) {
            continue;
        }
        if (reply.size > capacity) {
            uint8_t discard[32];
            size_t remaining = reply.size;
            while (remaining) {
                size_t chunk = remaining < sizeof(discard) ? remaining : sizeof(discard);
                if (!read_exact(discard, chunk, start, timeout)) {
                    s_status = USB_LIBRARY_WAIT_BRIDGE;
                    return USB_EXCHANGE_FAILED;
                }
                remaining -= chunk;
            }
            continue;
        }
        if (!read_exact(buffer, reply.size, start, timeout)) {
            break;
        }
        if (reply.sequence == request.sequence && reply.crc == esp_crc32_le(0, buffer, reply.size)) {
            return reply.status == 0 ? reply.size : USB_REQUEST_REJECTED;
        }
    }
    s_status = USB_LIBRARY_WAIT_BRIDGE;
    return -1;
}

static void publish_catalog(const uint8_t *catalog)
{
    portENTER_CRITICAL(&s_catalog_lock);
    memcpy(s_titles, catalog + 2, sizeof(s_titles));
    portEXIT_CRITICAL(&s_catalog_lock);
    s_tracks = catalog[0] | ((uint32_t)catalog[1] << 8);
}

uint32_t usb_library_cached_tracks(void)
{
    return s_tracks;
}

uint32_t usb_library_scan(void)
{
    uint8_t catalog[2 + sizeof(s_titles)];
    int count = exchange(0, 1, catalog, sizeof(catalog));
    s_live_catalog_supported = count == (int)sizeof(catalog);
    if (count == (int)sizeof(catalog)) {
        publish_catalog(catalog);
    } else if (count == USB_REQUEST_REJECTED &&
               exchange(0, 0, catalog, 1) == 1) {
        /* Old bridge versions can still serve the seven numbered files. */
        s_tracks = catalog[0] & 0x7fu;
    } else {
        s_tracks = 0;
        return 0;
    }
    uint32_t tracks = s_tracks;
    s_status = tracks ? USB_LIBRARY_READY : USB_LIBRARY_EMPTY;
    return tracks;
}

void usb_library_refresh_active(void)
{
    if (!s_live_catalog_supported) {
        return;
    }
    uint8_t catalog[2 + sizeof(s_titles)];
    /* The reader owns the USB exchange during playback. Opcode 2 keeps its file open. */
    int count = exchange(0, 2, catalog, sizeof(catalog));
    if (count == (int)sizeof(catalog)) {
        publish_catalog(catalog);
    } else if (count == USB_REQUEST_REJECTED) {
        s_live_catalog_supported = false;
    }
}

void usb_library_copy_title(size_t index, char *title, size_t size)
{
    if (index < PLAYER_NUMBERED_TRACKS || index >= PLAYER_TRACK_LIMIT || !size) {
        return;
    }
    size_t count = size < PLAYER_TITLE_BYTES ? size : PLAYER_TITLE_BYTES;
    portENTER_CRITICAL(&s_catalog_lock);
    memcpy(title, s_titles[index - PLAYER_NUMBERED_TRACKS], count);
    portEXIT_CRITICAL(&s_catalog_lock);
    title[count - 1] = '\0';
}

int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer)
{
    int count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE);
    /* Retry the same position after a slow response or a damaged packet. */
    if (count == USB_EXCHANGE_FAILED) {
        count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE);
    }
    if (count >= 0) {
        s_status = USB_LIBRARY_READY;
    }
    if (count == USB_EXCHANGE_FAILED) {
        return USB_LIBRARY_READ_RETRY;
    }
    return count == USB_REQUEST_REJECTED ? -1 : count;
}
#else
esp_err_t usb_library_init(void) { return ESP_ERR_NOT_SUPPORTED; }
usb_library_status_t usb_library_status(void) { return USB_LIBRARY_UNAVAILABLE; }
uint32_t usb_library_scan(void) { return 0; }
void usb_library_refresh_active(void) {}
uint32_t usb_library_cached_tracks(void) { return 0; }
void usb_library_copy_title(size_t index, char *title, size_t size)
{
    (void)index;
    (void)title;
    (void)size;
}
int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer)
{
    (void)slot;
    (void)offset;
    (void)buffer;
    return -1;
}
#endif
