#ifndef USB_LIBRARY_H
#define USB_LIBRARY_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define USB_LIBRARY_BLOCK_SIZE 4096

esp_err_t usb_library_init(void);
uint32_t usb_library_scan(void);
/* Slot numbers are 1–6. Returns bytes read, zero at EOF, or -1 on failure. */
int usb_library_read(unsigned slot, uint32_t offset, uint8_t *buffer);

#endif
