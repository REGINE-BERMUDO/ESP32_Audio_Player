#ifndef USB_LIBRARY_H
#define USB_LIBRARY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include "esp_err.h"

#define USB_LIBRARY_BLOCK_SIZE 4096
#define USB_LIBRARY_READ_RETRY (-2)

typedef enum {
    USB_LIBRARY_UNAVAILABLE,
    USB_LIBRARY_WAIT_CABLE,
    USB_LIBRARY_WAIT_BRIDGE,
    USB_LIBRARY_EMPTY,
    USB_LIBRARY_READY,
} usb_library_status_t;

esp_err_t usb_library_init(void);
usb_library_status_t usb_library_status(void);
bool usb_library_request_scan(void);
bool usb_library_scan_pending(void);
void usb_library_refresh_active(const atomic_bool *stop);
uint32_t usb_library_cached_tracks(void);
uint32_t usb_library_duration_ms(size_t index);
void usb_library_copy_title(size_t index, char *title, size_t size);
/* Slots start at 1. Returns bytes read, zero at EOF, -1 on rejection,
 * or USB_LIBRARY_READ_RETRY on a temporary connection failure. */
int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer, const atomic_bool *stop);

#endif
