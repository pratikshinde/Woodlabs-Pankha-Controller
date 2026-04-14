/*
 * web_server.h — HTTP server routes and handlers
 */
#pragma once

#include "esp_err.h"
#include "pankha_common.h"

/**
 * Start the HTTP web server and register all routes.
 * @param ctx  Pointer to the global application context
 * @return ESP_OK on success
 */
esp_err_t web_server_start(pankha_ctx_t *ctx);
