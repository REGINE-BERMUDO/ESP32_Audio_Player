#ifndef WIFI_CONNECTION_H
#define WIFI_CONNECTION_H

#include <stdbool.h>

#include "esp_err.h"

/* Start joining Wi-Fi in the background. Call once at startup. */
esp_err_t wifi_connection_start(const char *ssid, const char *password);
bool wifi_connection_is_ready(void);

#endif
