/*
 * ir_remote.h — Dyson Air Purifier IR remote decoder using RMT peripheral
 */
#pragma once

#include "esp_err.h"
#include "pankha_common.h"

/**
 * Initialise the RMT receiver for IR decoding.
 * @param gpio_num  GPIO connected to IR receiver module (e.g. TSOP1738)
 * @param cmd_queue FreeRTOS queue to send decoded ir_command_t values
 * @return ESP_OK on success
 */
esp_err_t ir_remote_init(int gpio_num, QueueHandle_t cmd_queue);

/**
 * IR receiver FreeRTOS task.
 * Continuously receives and decodes Dyson PDM IR signals.
 * Decoded commands are sent to the cmd_queue provided at init.
 * @param arg  Unused (NULL)
 */
void ir_receiver_task(void *arg);
