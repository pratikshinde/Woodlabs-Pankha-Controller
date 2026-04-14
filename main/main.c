/*
 * main.c — TVM Pankha Controller (ESP-IDF v5.5.1)
 *
 * Application entry point: initialises all subsystems, creates FreeRTOS tasks,
 * and runs the central event dispatcher for IR remote commands and button presses.
 *
 * State Machine (via IR Power button):
 *   OFF → BALANCE → RUNNING → BALANCE → OFF → ...
 *
 * IR Button Mapping:
 *   POWER       → Toggle: RUNNING→BALANCE→OFF→BALANCE
 *   SPEED_UP    → Next speed profile (1→2→3, wraps)
 *   SPEED_DOWN  → Previous speed profile (3→2→1, wraps)
 *   OSCILLATION → Start/stop waveform (toggle BALANCE↔RUNNING)
 */
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "pankha_common.h"
#include "driver/gpio.h"
#include "dac_mcp4725.h"
#include "gpio_control.h"
#include "nvs_settings.h"
#include "waveform.h"
#include "ir_remote.h"
#include "wifi_ap.h"
#include "web_server.h"
#include "dns_server.h"

static const char *TAG = "MAIN";

/* ======================== WIFI CREDENTIALS ======================== */
#define WIFI_SSID     "TVM Pakha Controller"
#define WIFI_PASSWORD "Pakha@123"

/* ======================== GLOBAL CONTEXT ======================== */
static pankha_ctx_t g_ctx;

/* ======================== STATE TRANSITIONS ======================== */

static void enter_state_off(void)
{
    ESP_LOGI(TAG, ">>> STATE: OFF");
    waveform_stop(&g_ctx);
    dac_mcp4725_set_voltage(0);
    relay_set(false);
    led_builtin_set(false);

    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    g_ctx.state = PANKHA_STATE_OFF;
    /* Cancel any active auto-off timer */
    g_ctx.auto_off_hours = 0;
    g_ctx.auto_off_start_us = 0;
    xSemaphoreGive(g_ctx.mutex);
}

static void enter_state_balance(void)
{
    ESP_LOGI(TAG, ">>> STATE: BALANCE");
    waveform_stop(&g_ctx);

    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    g_ctx.state = PANKHA_STATE_BALANCE;
    uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * g_ctx.min_amp_pct / 100.0f);
    xSemaphoreGive(g_ctx.mutex);

    relay_set(true);
    dac_mcp4725_set_voltage(min_v);
}

static void enter_state_running(void)
{
    ESP_LOGI(TAG, ">>> STATE: RUNNING");

    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    g_ctx.state = PANKHA_STATE_RUNNING;
    int spd = g_ctx.current_speed;
    xSemaphoreGive(g_ctx.mutex);

    relay_set(true);
    waveform_apply_speed(&g_ctx, spd > 0 ? spd : 1);
    waveform_start(&g_ctx);
}

/* ======================== IR COMMAND HANDLER ======================== */

static void handle_ir_command(ir_command_t cmd)
{
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    pankha_state_t cur = g_ctx.state;
    int speed = g_ctx.current_speed;
    xSemaphoreGive(g_ctx.mutex);

    switch (cmd) {

    case IR_CMD_POWER:
        /* Power toggle: RUNNING → BALANCE → OFF → BALANCE */
        switch (cur) {
        case PANKHA_STATE_RUNNING:
            enter_state_balance();
            break;
        case PANKHA_STATE_BALANCE:
            enter_state_off();
            break;
        case PANKHA_STATE_OFF:
            enter_state_balance();
            break;
        }
        break;

    case IR_CMD_SPEED_UP:
        if (speed < 3) {
            speed++;
        } else {
            speed = 1;  /* wrap around */
        }
        waveform_apply_speed(&g_ctx, speed);
        ESP_LOGI(TAG, "IR: Speed UP → Profile %d", speed);
        break;

    case IR_CMD_SPEED_DOWN:
        if (speed > 1) {
            speed--;
        } else {
            speed = 3;  /* wrap around */
        }
        waveform_apply_speed(&g_ctx, speed);
        ESP_LOGI(TAG, "IR: Speed DOWN → Profile %d", speed);
        break;

    case IR_CMD_OSCILLATION:
        /* Toggle waveform: BALANCE ↔ RUNNING */
        if (cur == PANKHA_STATE_RUNNING) {
            enter_state_balance();
            ESP_LOGI(TAG, "IR: Oscillation → STOP (balance)");
        } else if (cur == PANKHA_STATE_BALANCE) {
            enter_state_running();
            ESP_LOGI(TAG, "IR: Oscillation → START");
        } else {
            ESP_LOGW(TAG, "IR: Oscillation ignored (state=OFF)");
        }
        break;

    case IR_CMD_TIMER_UP:
        /* Cycle UP: OFF→1→2→3→OFF */
        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        if (g_ctx.auto_off_hours >= 3) {
            g_ctx.auto_off_hours = 0;
            g_ctx.auto_off_start_us = 0;
            ESP_LOGI(TAG, "IR: Auto-off timer DISABLED");
        } else {
            g_ctx.auto_off_hours++;
            g_ctx.auto_off_start_us = esp_timer_get_time();
            ESP_LOGI(TAG, "IR: Auto-off timer set to %d hour(s)", g_ctx.auto_off_hours);
        }
        xSemaphoreGive(g_ctx.mutex);
        break;

    case IR_CMD_TIMER_DOWN:
        /* Cycle DOWN: OFF→3→2→1→OFF */
        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        if (g_ctx.auto_off_hours <= 0) {
            g_ctx.auto_off_hours = 3;
            g_ctx.auto_off_start_us = esp_timer_get_time();
            ESP_LOGI(TAG, "IR: Auto-off timer set to 3 hour(s)");
        } else {
            g_ctx.auto_off_hours--;
            if (g_ctx.auto_off_hours == 0) {
                g_ctx.auto_off_start_us = 0;
                ESP_LOGI(TAG, "IR: Auto-off timer DISABLED");
            } else {
                g_ctx.auto_off_start_us = esp_timer_get_time();
                ESP_LOGI(TAG, "IR: Auto-off timer set to %d hour(s)", g_ctx.auto_off_hours);
            }
        }
        xSemaphoreGive(g_ctx.mutex);
        break;

    default:
        break;
    }
}

/* ======================== BUTTON HANDLER TASK ======================== */

static void button_task(void *arg)
{
    ESP_LOGI(TAG, "Button task started");

    while (1) {
        if (mode_button_pressed()) {
            ESP_LOGI(TAG, "Mode button pressed");

            xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
            g_ctx.config_mode = !g_ctx.config_mode;
            bool is_config = g_ctx.config_mode;
            xSemaphoreGive(g_ctx.mutex);

            if (is_config) {
                /* Entering Configuration mode */
                waveform_stop(&g_ctx);
                xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
                uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * g_ctx.min_amp_pct / 100.0f);
                g_ctx.state = PANKHA_STATE_BALANCE;
                xSemaphoreGive(g_ctx.mutex);
                dac_mcp4725_set_voltage(min_v);
                ESP_LOGI(TAG, "=== CONFIGURATION MODE ===");
            } else {
                /* Entering Run mode */
                xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
                int spd = g_ctx.current_speed;
                xSemaphoreGive(g_ctx.mutex);
                waveform_apply_speed(&g_ctx, spd > 0 ? spd : 1);
                waveform_start(&g_ctx);
                xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
                g_ctx.state = PANKHA_STATE_RUNNING;
                xSemaphoreGive(g_ctx.mutex);
                ESP_LOGI(TAG, "=== RUN MODE ===");
            }

            /* Debounce hold-off */
            vTaskDelay(pdMS_TO_TICKS(500));
        }

        vTaskDelay(pdMS_TO_TICKS(20));  /* Poll every 20ms */
    }
}

/* ======================== CONFIG LED BLINK TASK ======================== */

static void config_led_task(void *arg)
{
    bool led_on = false;
    while (1) {
        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        bool is_config = g_ctx.config_mode;
        xSemaphoreGive(g_ctx.mutex);

        if (is_config) {
            led_on = !led_on;
            led_builtin_set(led_on);
        } else {
            led_builtin_set(false);
            led_on = false;
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/* ======================== IR DISPATCHER TASK ======================== */

static void ir_dispatch_task(void *arg)
{
    ir_command_t cmd;
    ESP_LOGI(TAG, "IR dispatcher task started");

    while (1) {
        if (xQueueReceive(g_ctx.ir_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            handle_ir_command(cmd);
        }
    }
}

/* ======================== AUTO-OFF TIMER TASK ======================== */

static void auto_off_task(void *arg)
{
    ESP_LOGI(TAG, "Auto-off timer task started");

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));  /* Check every second */

        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        int hours = g_ctx.auto_off_hours;
        int64_t start = g_ctx.auto_off_start_us;
        pankha_state_t state = g_ctx.state;
        xSemaphoreGive(g_ctx.mutex);

        if (hours > 0 && start > 0 && state != PANKHA_STATE_OFF) {
            int64_t elapsed_us = esp_timer_get_time() - start;
            int64_t target_us = (int64_t)hours * 3600LL * 1000000LL;

            if (elapsed_us >= target_us) {
                ESP_LOGI(TAG, "Auto-off timer expired (%d hour(s)). Powering OFF.", hours);
                enter_state_off();
            } else {
                /* Log remaining time every 5 minutes */
                int64_t remaining_s = (target_us - elapsed_us) / 1000000LL;
                if (remaining_s % 300 == 0 && remaining_s > 0) {
                    ESP_LOGI(TAG, "Auto-off: %lld min remaining",
                             (long long)(remaining_s / 60));
                }
            }
        }
    }
}

/* ======================== APP_MAIN ======================== */

void app_main(void)
{
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  TVM Pankha Controller — ESP-IDF v5.5");
    ESP_LOGI(TAG, "========================================");

    /* --- Initialise context --- */
    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.mutex          = xSemaphoreCreateMutex();
    g_ctx.waveform_events = xEventGroupCreate();
    g_ctx.ir_cmd_queue   = xQueueCreate(8, sizeof(ir_command_t));
    g_ctx.state          = PANKHA_STATE_OFF;
    g_ctx.config_mode    = false;
    g_ctx.current_speed  = 1;

    /* --- NVS & Settings --- */
    ESP_LOGI(TAG, "Initialising NVS...");
    ESP_ERROR_CHECK(nvs_settings_init());
    settings_load(&g_ctx.settings);

    /* Copy settings to active params */
    g_ctx.pull_time_ms   = g_ctx.settings.pull_time_ms;
    g_ctx.release_time_ms = g_ctx.settings.release_time_ms;
    g_ctx.min_amp_pct    = g_ctx.settings.min_amp_pct;
    g_ctx.max_amp_pct    = g_ctx.settings.max_amp_pct;

    /* --- GPIO --- */
    ESP_LOGI(TAG, "Initialising GPIO...");
    ESP_ERROR_CHECK(gpio_control_init());

    /* --- MCP4725 DAC --- */
    ESP_LOGI(TAG, "Initialising MCP4725 DAC...");
    ESP_ERROR_CHECK(dac_mcp4725_init(GPIO_I2C_SDA, GPIO_I2C_SCL, MCP4725_I2C_ADDR));

    /* Boot LED flash and DAC zero */
    led_pull_set(true);
    led_release_set(true);
    vTaskDelay(pdMS_TO_TICKS(500));
    dac_mcp4725_set_voltage(0);
    led_pull_set(false);
    led_release_set(false);

    /* --- IR Remote --- */
    ESP_LOGI(TAG, "Initialising IR remote...");
    ESP_ERROR_CHECK(ir_remote_init(GPIO_IR_RECEIVER, g_ctx.ir_cmd_queue));

    /* --- WiFi SoftAP --- */
    ESP_LOGI(TAG, "Starting WiFi AP...");
    ESP_ERROR_CHECK(wifi_ap_init(WIFI_SSID, WIFI_PASSWORD));

    /* --- DNS Captive Portal --- */
    ESP_LOGI(TAG, "Starting DNS captive portal...");
    ESP_ERROR_CHECK(dns_server_start());

    /* --- Web Server --- */
    ESP_LOGI(TAG, "Starting web server...");
    ESP_ERROR_CHECK(web_server_start(&g_ctx));

    /* --- 30-second startup hold (relay ON, DAC at min) ---
     * Required for motor stabilisation before waveform begins.
     * Web UI is reachable during this hold — user can connect and see the dashboard.
     */
    ESP_LOGI(TAG, "Startup hold: relay ON, DAC at min amplitude (30s)...");
    relay_set(true);
    uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * g_ctx.min_amp_pct / 100.0f);
    int64_t hold_start = esp_timer_get_time();
    while ((esp_timer_get_time() - hold_start) < 30000000LL) {  /* 30 seconds */
        dac_mcp4725_set_voltage(min_v);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    /* --- Check initial mode (button state at boot) --- */
    vTaskDelay(pdMS_TO_TICKS(100));
    bool btn_pressed = (gpio_get_level(GPIO_MODE_BUTTON) == 0);
    g_ctx.config_mode = btn_pressed;

    if (g_ctx.config_mode) {
        ESP_LOGI(TAG, "Starting in CONFIGURATION mode");
        g_ctx.state = PANKHA_STATE_BALANCE;
        dac_mcp4725_set_voltage(min_v);
    } else {
        ESP_LOGI(TAG, "Starting in RUN mode");
        g_ctx.state = PANKHA_STATE_RUNNING;
        waveform_apply_speed(&g_ctx, 1);
    }

    /* --- Create FreeRTOS tasks --- */
    xTaskCreatePinnedToCore(waveform_task,    "waveform",     4096, &g_ctx, 10, NULL, 1);
    xTaskCreatePinnedToCore(ir_receiver_task, "ir_receiver",  4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(ir_dispatch_task,  "ir_dispatch",  4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(button_task,      "button",       4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(config_led_task,  "config_led",   1024, NULL,    2, NULL, 0);
    xTaskCreatePinnedToCore(auto_off_task,    "auto_off",     4096, NULL,    3, NULL, 0);

    /* --- Start waveform if in run mode --- */
    if (!g_ctx.config_mode) {
        waveform_start(&g_ctx);
    }

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  System ready.  Mode: %s",
             g_ctx.config_mode ? "CONFIGURATION" : "RUN");
    ESP_LOGI(TAG, "  WiFi: %s  |  Password: %s", WIFI_SSID, WIFI_PASSWORD);
    ESP_LOGI(TAG, "  Web UI: http://192.168.4.1");
    ESP_LOGI(TAG, "  IR Remote: Dyson (GPIO%d)", GPIO_IR_RECEIVER);
    ESP_LOGI(TAG, "========================================");
}

