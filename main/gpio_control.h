/*
 * gpio_control.h — Relay, LED, and mode button GPIO control
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>

/** Initialise all GPIO pins (relay, LEDs, mode button). */
esp_err_t gpio_control_init(void);

/** Set relay state (GPIO17). true = ON (motor powered). */
void relay_set(bool on);

/** Get current relay state. */
bool relay_get(void);

/** Set Pull-phase LED (GPIO18). */
void led_pull_set(bool on);

/** Set Release-phase LED (GPIO23). */
void led_release_set(bool on);

/** Set built-in LED (GPIO2) — config mode indicator. */
void led_builtin_set(bool on);

/**
 * Read mode button with debounce (GPIO0, active LOW).
 * Returns true if a valid button press edge is detected (HIGH→LOW transition).
 * Call periodically (e.g. every 20ms).
 */
bool mode_button_pressed(void);
