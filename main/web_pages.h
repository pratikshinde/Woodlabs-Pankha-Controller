/*
 * web_pages.h — HTML page content generators
 */
#pragma once

#include "esp_http_server.h"
#include "pankha_common.h"

/**
 * Send the main Dashboard page (chunked).
 * Shows status, speed selection, config access button.
 */
void web_send_dashboard_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send the Test page (chunked).
 * Test controls with AJAX-based progress polling.
 */
void web_send_test_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send the Settings page (chunked). PIN-protected.
 * Tabbed speed profile editor with per-speed min/max amp, pull/release time.
 */
void web_send_settings_page(httpd_req_t *req, pankha_ctx_t *ctx);
