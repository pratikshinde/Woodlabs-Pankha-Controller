/*
 * dns_server.h — Captive portal DNS server
 * Redirects all DNS queries to the AP's own IP address.
 */
#pragma once

#include "esp_err.h"

/**
 * Start the captive portal DNS server.
 * Spawns a FreeRTOS task that listens on UDP port 53 and responds
 * to every DNS query with the AP's IP (192.168.4.1).
 * @return ESP_OK on success
 */
esp_err_t dns_server_start(void);
