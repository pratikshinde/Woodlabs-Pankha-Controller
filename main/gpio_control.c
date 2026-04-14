/*
 * gpio_control.c — Relay, LED, and mode button GPIO control
 */
#include "gpio_control.h"
#include "pankha_common.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "GPIO_CTL";

static bool s_relay_state = false;

/* Debounce state for mode button */
static bool     s_last_raw      = true;   /* GPIO0 has pull-up, idle = HIGH */
static bool     s_stable        = true;
static int64_t  s_debounce_time = 0;
static const int64_t DEBOUNCE_US = 50000;  /* 50 ms */

esp_err_t gpio_control_init(void)
{
    /* --- Output pins --- */
    gpio_config_t out_cfg = {
        .pin_bit_mask = (1ULL << GPIO_RELAY)      |
                        (1ULL << GPIO_LED_PULL)    |
                        (1ULL << GPIO_LED_RELEASE) |
                        (1ULL << GPIO_BUILTIN_LED),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&out_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Output GPIO config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Start all outputs LOW */
    gpio_set_level(GPIO_RELAY,       0);
    gpio_set_level(GPIO_LED_PULL,    0);
    gpio_set_level(GPIO_LED_RELEASE, 0);
    gpio_set_level(GPIO_BUILTIN_LED, 0);
    s_relay_state = false;

    /* --- Mode button input (GPIO0, active LOW with external/internal pull-up) --- */
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << GPIO_MODE_BUTTON),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&btn_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Button GPIO config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "GPIO control initialised");
    return ESP_OK;
}

void relay_set(bool on)
{
    s_relay_state = on;
    gpio_set_level(GPIO_RELAY, on ? 1 : 0);
    ESP_LOGI(TAG, "Relay %s", on ? "ON" : "OFF");
}

bool relay_get(void)
{
    return s_relay_state;
}

void led_pull_set(bool on)
{
    gpio_set_level(GPIO_LED_PULL, on ? 1 : 0);
}

void led_release_set(bool on)
{
    gpio_set_level(GPIO_LED_RELEASE, on ? 1 : 0);
}

void led_builtin_set(bool on)
{
    gpio_set_level(GPIO_BUILTIN_LED, on ? 1 : 0);
}

bool mode_button_pressed(void)
{
    bool raw = gpio_get_level(GPIO_MODE_BUTTON);  /* HIGH = not pressed, LOW = pressed */
    int64_t now = esp_timer_get_time();

    if (raw != s_last_raw) {
        s_debounce_time = now;
        s_last_raw = raw;
    }

    if ((now - s_debounce_time) > DEBOUNCE_US) {
        if (raw != s_stable) {
            s_stable = raw;
            /* Return true only on falling edge (HIGH → LOW = button press) */
            if (!s_stable) {
                return true;
            }
        }
    }

    return false;
}
