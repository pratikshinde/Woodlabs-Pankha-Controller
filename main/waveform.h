/*
 * waveform.h — Pull/release waveform engine with speed profiles
 */
#pragma once

#include "pankha_common.h"

/**
 * Waveform generation FreeRTOS task.
 * Run at high priority (e.g. 10) for timing accuracy.
 * @param arg  Pointer to pankha_ctx_t
 */
void waveform_task(void *arg);

/**
 * Start waveform generation.
 * Sets WAVEFORM_RUN_BIT in the event group, waking the task.
 */
void waveform_start(pankha_ctx_t *ctx);

/**
 * Stop waveform generation.
 * Clears WAVEFORM_RUN_BIT. DAC returns to min_amp_pct.
 */
void waveform_stop(pankha_ctx_t *ctx);

/**
 * Apply a speed profile (1, 2, or 3) from settings to the active waveform params.
 * Also triggers a param reload in the waveform task.
 */
void waveform_apply_speed(pankha_ctx_t *ctx, int profile);

/**
 * Run a test sequence of N cycles (blocking).
 * Only valid in Configuration Mode.
 * @param ctx       Application context
 * @param num_cycles Number of pull-release cycles to run
 */
void waveform_run_test(pankha_ctx_t *ctx, int num_cycles);
