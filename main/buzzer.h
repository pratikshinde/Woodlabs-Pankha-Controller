/*
 * buzzer.h — Buzzer feedback driver for TVM Pankha Controller
 */
#pragma once

#include "esp_err.h"
#include "pankha_common.h"

/** Initialise buzzer GPIO and background task. */
esp_err_t buzzer_init(pankha_ctx_t *ctx);

/** Queue a specific number of beeps (non-blocking). */
void buzzer_queue_beep(pankha_ctx_t *ctx, int count);
