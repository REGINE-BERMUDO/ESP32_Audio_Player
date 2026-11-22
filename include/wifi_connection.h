#ifndef WIFI_CONNECTION_H
#define WIFI_CONNECTION_H

#include "esp_err.h"

/* Join a Wi-Fi network and wait for an IP address. Call once at startup. */
esp_err_t wifi_connection_connect(const char *ssid, const char *password);

#endif
