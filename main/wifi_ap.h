/*
 * wifi_ap.h — WiFi SoftAP setup
 */
#pragma once

#include "esp_err.h"

/**
 * Initialise WiFi in SoftAP mode.
 * @param ssid      AP name (max 31 chars)
 * @param password  AP password (min 8 chars, or empty for open)
 * @return ESP_OK on success
 */
esp_err_t wifi_ap_init(const char *ssid, const char *password);
