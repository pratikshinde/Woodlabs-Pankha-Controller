/*
 * dac_mcp4725.h — MCP4725 12-bit I2C DAC driver
 * Uses ESP-IDF v5.x new I2C master driver
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

/**
 * Initialise the I2C master bus and add the MCP4725 device.
 * @param sda_gpio  SDA pin number
 * @param scl_gpio  SCL pin number
 * @param i2c_addr  7-bit I2C address (typically 0x60)
 * @return ESP_OK on success
 */
esp_err_t dac_mcp4725_init(int sda_gpio, int scl_gpio, uint8_t i2c_addr);

/**
 * Set DAC output voltage (fast-write mode, no EEPROM write).
 * Thread-safe — internally mutex-protected.
 * @param value  12-bit DAC value (0–4095)
 * @return ESP_OK on success
 */
esp_err_t dac_mcp4725_set_voltage(uint16_t value);

/**
 * Check if the last I2C transmission failed.
 * @return true if error detected, false otherwise.
 */
bool dac_mcp4725_has_error(void);
