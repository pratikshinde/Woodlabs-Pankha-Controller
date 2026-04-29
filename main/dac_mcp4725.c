/*
 * dac_mcp4725.c — MCP4725 12-bit I2C DAC driver implementation
 * Uses ESP-IDF v5.x i2c_master driver (new API)
 */
#include "dac_mcp4725.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "MCP4725";

static i2c_master_dev_handle_t s_dev_handle = NULL;
static SemaphoreHandle_t       s_mutex      = NULL;
static int64_t                 s_last_err_log_us = -20000000LL;  /* Rate-limit error logging */
static bool                    s_has_error = false;

esp_err_t dac_mcp4725_init(int sda_gpio, int scl_gpio, uint8_t i2c_addr)
{
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        ESP_LOGE(TAG, "Failed to create mutex");
        return ESP_ERR_NO_MEM;
    }

    /* --- Create I2C master bus --- */
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port   = I2C_NUM_0,
        .sda_io_num = sda_gpio,
        .scl_io_num = scl_gpio,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    i2c_master_bus_handle_t bus_handle;
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C bus init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* --- Add MCP4725 device on the bus --- */
    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = i2c_addr,
        .scl_speed_hz    = 400000,   /* 400 kHz fast mode */
    };

    ret = i2c_master_bus_add_device(bus_handle, &dev_cfg, &s_dev_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add MCP4725 at 0x%02X: %s", i2c_addr, esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "MCP4725 initialised at 0x%02X (SDA=%d, SCL=%d)", i2c_addr, sda_gpio, scl_gpio);

    /* Suppress noisy internal I2C driver errors (e.g. NACK when IC absent) */
    esp_log_level_set("i2c.master", ESP_LOG_NONE);

    return ESP_OK;
}

esp_err_t dac_mcp4725_set_voltage(uint16_t value)
{
    if (!s_dev_handle) {
        return ESP_ERR_INVALID_STATE;
    }

    if (value > 4095) {
        value = 4095;
    }

    /*
     * MCP4725 fast-write command (2 bytes, no EEPROM):
     *   Byte 0: [C2=0 C1=0 PD1=0 PD0=0 D11 D10 D9 D8]
     *   Byte 1: [D7 D6 D5 D4 D3 D2 D1 D0]
     */
    uint8_t data[2];
    data[0] = (value >> 8) & 0x0F;   /* Upper 4 bits (command + PD bits = 0) */
    data[1] = value & 0xFF;           /* Lower 8 bits */

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    esp_err_t ret = i2c_master_transmit(s_dev_handle, data, 2, 100);
    xSemaphoreGive(s_mutex);

    if (ret != ESP_OK) {
        s_has_error = true;
        /* Rate-limit error logging to once per 10 seconds to prevent serial flood */
        int64_t now = esp_timer_get_time();
        if ((now - s_last_err_log_us) > 10000000LL) {  /* 10 seconds */
            ESP_LOGW(TAG, "I2C transmit failed: %s (suppressing for 10s)", esp_err_to_name(ret));
            s_last_err_log_us = now;
        }
    } else {
        s_has_error = false;
    }

    return ret;
}

bool dac_mcp4725_has_error(void)
{
    return s_has_error;
}
