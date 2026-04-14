/*
 * web_pages.h — HTML page content generators
 */
#pragma once

#include "esp_http_server.h"
#include "pankha_common.h"

/**
 * Send the configuration dashboard page (chunked).
 * Shows stats, speed preview, mode switch button.
 */
void web_send_home_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send the run-mode control page (chunked).
 * Shows speed selection buttons and current profile.
 */
void web_send_run_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send the waveform / test settings page (chunked).
 * Shows min/max amp, pull/release time, test controls.
 */
void web_send_waveform_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send the speed profiles configuration page (chunked).
 */
void web_send_speed_page(httpd_req_t *req, pankha_ctx_t *ctx);

/**
 * Send a success confirmation page (chunked).
 * @param title   Page title
 * @param message Success message text
 * @param back_url URL for the "Back" button
 */
void web_send_success_page(httpd_req_t *req, const char *title,
                           const char *message, const char *back_url);
