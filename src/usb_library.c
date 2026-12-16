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
static atomic_bool s_scanning;
static uint32_t s_live_catalog_opcode;
enum { USB_EXCHANGE_FAILED = -1, USB_REQUEST_REJECTED = -2 };
static char s_titles[PLAYER_TRACK_LIMIT - PLAYER_NUMBERED_TRACKS][PLAYER_TITLE_BYTES];
static uint32_t s_durations[PLAYER_TRACK_LIMIT];
#define USB_CATALOG_TITLES_SIZE (2 + sizeof(s_titles))
#define USB_CATALOG_FULL_SIZE (USB_CATALOG_TITLES_SIZE + sizeof(s_durations))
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

#define USB_CANCEL_POLL_MS 20

static bool read_exact(void *destination, size_t size, TickType_t start, TickType_t timeout,
                       const atomic_bool *stop)
{
    uint8_t *position = destination;
    while (size > 0) {
        TickType_t elapsed = xTaskGetTickCount() - start;
        if (elapsed >= timeout || (stop && *stop)) {
            return false;
        }
        TickType_t wait = timeout - elapsed;
        if (stop && wait > pdMS_TO_TICKS(USB_CANCEL_POLL_MS)) {
            wait = pdMS_TO_TICKS(USB_CANCEL_POLL_MS);
        }
        int count = usb_serial_jtag_read_bytes(position, size, wait);
        if (count < 0) {
            return false;
        }
        position += count;
        size -= (size_t)count;
    }
    return true;
}

static int exchange(unsigned slot, uint32_t offset, uint8_t *buffer, size_t capacity,
                    const atomic_bool *stop)
{
    if (stop && *stop) {
        return USB_EXCHANGE_FAILED;
    }
    usb_library_status_t status = usb_library_status();
    if (status == USB_LIBRARY_UNAVAILABLE || status == USB_LIBRARY_WAIT_CABLE) {
        s_status = status;
        return -1;
    }
    /* A live catalog poll must yield quickly to the audio reader. */
    const TickType_t timeout = pdMS_TO_TICKS(slot != 0 ? 250 : (offset == 2 || offset == 4) ? 40 : 150);
    const usb_request_t request = { {'P', 'P', 'L', 'Q'}, ++s_sequence, slot, offset };
    TickType_t write_timeout = stop ? pdMS_TO_TICKS(USB_CANCEL_POLL_MS) : timeout;
    if (usb_serial_jtag_write_bytes(&request, sizeof(request), write_timeout) != (int)sizeof(request)) {
        s_status = USB_LIBRARY_WAIT_BRIDGE;
        return -1;
    }

    const TickType_t start = xTaskGetTickCount();
    uint32_t magic = 0;
    const uint32_t reply_magic = UINT32_C(0x50504c52); /* PPLR in byte order */
    uint8_t byte;
    while (read_exact(&byte, 1, start, timeout, stop)) {
        magic = (magic << 8) | byte;
        if (magic != reply_magic) {
            continue;
        }
        magic = 0;
        usb_reply_t reply;
        if (!read_exact(&reply, sizeof(reply), start, timeout, stop)) {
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
                if (!read_exact(discard, chunk, start, timeout, stop)) {
                    s_status = USB_LIBRARY_WAIT_BRIDGE;
                    return USB_EXCHANGE_FAILED;
                }
                remaining -= chunk;
            }
            continue;
        }
        if (!read_exact(buffer, reply.size, start, timeout, stop)) {
            break;
        }
        if (reply.sequence == request.sequence && reply.crc == esp_crc32_le(0, buffer, reply.size)) {
            return reply.status == 0 ? reply.size : USB_REQUEST_REJECTED;
        }
    }
    s_status = USB_LIBRARY_WAIT_BRIDGE;
    return -1;
}

static void publish_catalog(const uint8_t *catalog, size_t size)
{
    portENTER_CRITICAL(&s_catalog_lock);
    if (size >= USB_CATALOG_TITLES_SIZE) {
        memcpy(s_titles, catalog + 2, sizeof(s_titles));
    } else {
        memset(s_titles, 0, sizeof(s_titles));
    }
    if (size >= USB_CATALOG_FULL_SIZE) {
        memcpy(s_durations, catalog + USB_CATALOG_TITLES_SIZE, sizeof(s_durations));
    } else {
        memset(s_durations, 0, sizeof(s_durations));
    }
    portEXIT_CRITICAL(&s_catalog_lock);
    s_tracks = size >= 2 ? catalog[0] | ((uint32_t)catalog[1] << 8) : size == 1 ? catalog[0] & 0x7fu : 0;
}

uint32_t usb_library_cached_tracks(void)
{
    return s_tracks;
}

static void scan_task(void *arg)
{
    (void)arg;
    uint8_t catalog[USB_CATALOG_FULL_SIZE];
    int count = exchange(0, 3, catalog, sizeof(catalog), NULL);
    if (count == USB_REQUEST_REJECTED) {
        count = exchange(0, 1, catalog, sizeof(catalog), NULL);
    }
    s_live_catalog_opcode = 0;
    if (count == (int)USB_CATALOG_FULL_SIZE || count == (int)USB_CATALOG_TITLES_SIZE) {
        s_live_catalog_opcode = count == (int)USB_CATALOG_FULL_SIZE ? 4 : 2;
        publish_catalog(catalog, count);
    } else if (count == USB_REQUEST_REJECTED && exchange(0, 0, catalog, 1, NULL) == 1) {
        publish_catalog(catalog, 1);
    } else {
        s_tracks = 0;
        goto done;
    }
    uint32_t tracks = s_tracks;
    s_status = tracks ? USB_LIBRARY_READY : USB_LIBRARY_EMPTY;
done:
    s_scanning = false;
    vTaskDelete(NULL);
}

bool usb_library_request_scan(void)
{
    if (atomic_exchange(&s_scanning, true)) {
        return true;
    }
    if (xTaskCreate(scan_task, "usb_catalog", 3072, NULL, 2, NULL) != pdPASS) {
        s_scanning = false;
        return false;
    }
    return true;
}

bool usb_library_scan_pending(void)
{
    return s_scanning;
}

void usb_library_refresh_active(const atomic_bool *stop)
{
    if (!s_live_catalog_opcode) {
        return;
    }
    uint8_t catalog[USB_CATALOG_FULL_SIZE];
    /* The reader owns the USB exchange during playback. Live opcodes keep its file open. */
    int count = exchange(0, s_live_catalog_opcode, catalog, sizeof(catalog), stop);
    size_t expected = s_live_catalog_opcode == 4 ? USB_CATALOG_FULL_SIZE : USB_CATALOG_TITLES_SIZE;
    if (count == (int)expected) {
        publish_catalog(catalog, expected);
    } else if (count == USB_REQUEST_REJECTED) {
        s_live_catalog_opcode = 0;
    }
}

uint32_t usb_library_duration_ms(size_t index)
{
    if (index >= PLAYER_TRACK_LIMIT) {
        return 0;
    }
    portENTER_CRITICAL(&s_catalog_lock);
    uint32_t duration = s_durations[index];
    portEXIT_CRITICAL(&s_catalog_lock);
    return duration;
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

int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer, const atomic_bool *stop)
{
    int count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE, stop);
    /* Retry the same position after a slow response or a damaged packet. */
    if (count == USB_EXCHANGE_FAILED && !*stop) {
        count = exchange(slot, offset, buffer, USB_LIBRARY_BLOCK_SIZE, stop);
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
bool usb_library_request_scan(void) { return false; }
bool usb_library_scan_pending(void) { return false; }
void usb_library_refresh_active(const atomic_bool *stop) { (void)stop; }
uint32_t usb_library_cached_tracks(void) { return 0; }
uint32_t usb_library_duration_ms(size_t index) { (void)index; return 0; }
void usb_library_copy_title(size_t index, char *title, size_t size)
{
    (void)index;
    (void)title;
    (void)size;
}
int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer, const atomic_bool *stop)
{
    (void)slot;
    (void)offset;
    (void)buffer;
    (void)stop;
    return -1;
}
#endif
