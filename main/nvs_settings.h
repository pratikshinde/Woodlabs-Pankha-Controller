/*
 * nvs_settings.h — NVS persistent settings load/save
 */
#pragma once

#include "esp_err.h"
#include "pankha_common.h"

/** Initialise NVS flash subsystem. Call once at boot. */
esp_err_t nvs_settings_init(void);

/** Load settings from NVS. Falls back to defaults on first boot. */
esp_err_t settings_load(pankha_settings_t *s);

/** Save all settings to NVS. */
esp_err_t settings_save(const pankha_settings_t *s);

/** Save only DAC waveform parameters (min/max amp, pull/release time). */
esp_err_t settings_save_dac(const pankha_settings_t *s);

/** Save only speed profiles. */
esp_err_t settings_save_speeds(const pankha_settings_t *s);
