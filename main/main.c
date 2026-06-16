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
#include <string.h>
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
#include "buzzer.h"

static const char *TAG = "MAIN";


/* ======================== WIFI CREDENTIALS ======================== */
#define WIFI_SSID     "TVM Pakha Controller"
#define WIFI_PASSWORD "Pakha@123"

/* ======================== GLOBAL CONTEXT ======================== */
static pankha_ctx_t g_ctx;

/* One-shot task to handle the 5-second motor power delay during shutdown */
static TaskHandle_t s_relay_off_task_handle = NULL;
static TaskHandle_t s_startup_task_handle   = NULL;

static void relay_off_delay_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(5000));
    
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    if (g_ctx.state == PANKHA_STATE_OFF) {
        relay_set(false);
        ESP_LOGI(TAG, "Soft Shutdown: Motor relay switched OFF after 5s delay");
    }
    xSemaphoreGive(g_ctx.mutex);
    
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    s_relay_off_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    vTaskDelete(NULL);
}

static void startup_sequence_task(void *arg)
{
    ESP_LOGI(TAG, "Startup Sequence: Holding BALANCE for 10s...");
    vTaskDelay(pdMS_TO_TICKS(10000));
    
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    bool still_bal = (g_ctx.state == PANKHA_STATE_BALANCE);
    bool in_cfg    = g_ctx.config_mode;
    xSemaphoreGive(g_ctx.mutex);

    if (still_bal && !in_cfg) {
        ESP_LOGI(TAG, "Startup Sequence: Transitioning to RUNNING");
        enter_state_running();
    } else {
        ESP_LOGI(TAG, "Startup Sequence: Aborted (state changed or config mode active)");
    }
    
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    s_startup_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    vTaskDelete(NULL);
}

void start_startup_sequence(void)
{
    /* Cancel any pending startup sequence safely */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t startup_tmp = s_startup_task_handle;
    s_startup_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (startup_tmp != NULL) vTaskDelete(startup_tmp);

    /* Cancel any pending relay-off task safely */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t off_tmp = s_relay_off_task_handle;
    s_relay_off_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (off_tmp != NULL) vTaskDelete(off_tmp);
    
    enter_state_balance();
    xTaskCreate(startup_sequence_task, "startup_seq", 3072, NULL, 5, &s_startup_task_handle);
}

/* ======================== STATE TRANSITIONS ======================== */

void enter_state_off(void)
{
    ESP_LOGI(TAG, ">>> Soft Shutdown initiated: Stopping waveform, Clutch MIN (5s delay)...");
    waveform_stop(&g_ctx);
    
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    g_ctx.state = PANKHA_STATE_OFF;
    float min_amp = g_ctx.min_amp_pct;
    if (min_amp > 0.0f && min_amp < CLUTCH_SAFE_MIN_PCT) min_amp = CLUTCH_SAFE_MIN_PCT;
    uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * min_amp / 100.0f);
    /* Cancel any active auto-off timer */
    g_ctx.auto_off_hours = 0;
    g_ctx.auto_off_start_us = 0;
    xSemaphoreGive(g_ctx.mutex);

    /* Keep relay ON for now, but set clutch to min */
    dac_mcp4725_set_voltage(min_v);
    led_builtin_set(false);

    /* Cancel any pending startup sequence safely */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t startup_tmp = s_startup_task_handle;
    s_startup_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (startup_tmp != NULL && startup_tmp != xTaskGetCurrentTaskHandle()) {
        vTaskDelete(startup_tmp);
    }

    /* Cancel any previous relay-off task safely and spawn a new one */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t off_tmp = s_relay_off_task_handle;
    s_relay_off_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (off_tmp != NULL && off_tmp != xTaskGetCurrentTaskHandle()) {
        vTaskDelete(off_tmp);
    }
    
    xTaskCreate(relay_off_delay_task, "relay_off_tmr", 2048, NULL, 5, &s_relay_off_task_handle);
}

void enter_state_balance(void)
{
    ESP_LOGI(TAG, ">>> STATE: BALANCE");
    waveform_stop(&g_ctx);

    /* Cancel relay-off task if it was pending (user turned fan back on quickly) */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t off_tmp = s_relay_off_task_handle;
    s_relay_off_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (off_tmp != NULL) {
        vTaskDelete(off_tmp);
    }

    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    g_ctx.state = PANKHA_STATE_BALANCE;
    float min_amp = g_ctx.min_amp_pct;
    if (min_amp > 0.0f && min_amp < CLUTCH_SAFE_MIN_PCT) min_amp = CLUTCH_SAFE_MIN_PCT;
    uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * min_amp / 100.0f);
    xSemaphoreGive(g_ctx.mutex);

    relay_set(true);
    dac_mcp4725_set_voltage(min_v);
}

void enter_state_running(void)
{
    ESP_LOGI(TAG, ">>> STATE: RUNNING");

    /* Cancel any pending startup sequence safely */
    xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
    TaskHandle_t startup_tmp = s_startup_task_handle;
    s_startup_task_handle = NULL;
    xSemaphoreGive(g_ctx.mutex);
    if (startup_tmp != NULL && startup_tmp != xTaskGetCurrentTaskHandle()) {
        vTaskDelete(startup_tmp);
    }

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
    g_ctx.last_interaction_us = esp_timer_get_time(); /* Track activity */
    xSemaphoreGive(g_ctx.mutex);

    switch (cmd) {

    case IR_CMD_POWER:
        /* Power button logic: 
         * If OFF -> go to BALANCE (Motor ON, Clutch Min)
         * If BALANCE or RUNNING -> go to OFF (Motor OFF, Clutch Min)
         */
        if (cur == PANKHA_STATE_OFF) {
            start_startup_sequence();
        } else {
            enter_state_off();
        }
        buzzer_queue_beep(&g_ctx, 1);
        break;

    case IR_CMD_SPEED_UP:
        /* Speed UP: clamp at 3 */
        if (speed < 3) {
            speed++;
            waveform_apply_speed(&g_ctx, speed);
            ESP_LOGI(TAG, "IR: Speed UP → Profile %d", speed);
            buzzer_queue_beep(&g_ctx, speed);
        } else {
            ESP_LOGD(TAG, "IR: Speed UP ignored (already at max)");
        }
        break;

    case IR_CMD_SPEED_DOWN:
        /* Speed DOWN: clamp at 1 */
        if (speed > 1) {
            speed--;
            waveform_apply_speed(&g_ctx, speed);
            ESP_LOGI(TAG, "IR: Speed DOWN → Profile %d", speed);
            buzzer_queue_beep(&g_ctx, speed);
        } else {
            ESP_LOGD(TAG, "IR: Speed DOWN ignored (already at min)");
        }
        break;

    case IR_CMD_OSCILLATION:
        /* Oscillation logic:
         * If moving -> return to BALANCE (Clutch Min)
         * Otherwise -> START at Speed Profile 1
         */
        if (cur == PANKHA_STATE_RUNNING) {
            enter_state_balance();
            ESP_LOGI(TAG, "IR: Oscillation → STOP (Clutch Min)");
        } else {
            /* Force Speed 1 on start */
            waveform_apply_speed(&g_ctx, 1);
            enter_state_running();
            ESP_LOGI(TAG, "IR: Oscillation → START (Speed 1)");
        }
        buzzer_queue_beep(&g_ctx, 1);
        break;

    case IR_CMD_TIMER_UP:
        /* Timer steps: OFF -> 3 -> 6 -> 9 -> 12 -> OFF */
        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        if (g_ctx.auto_off_hours >= 12) {
            g_ctx.auto_off_hours = 0;
            g_ctx.auto_off_start_us = 0;
            ESP_LOGI(TAG, "IR: Auto-off timer DISABLED");
            /* Optionally feedback for disable? User didn't specify. 
               Maybe a single beep or no beep. For now, following timer rules. */
        } else {
            g_ctx.auto_off_hours += 3;
            g_ctx.auto_off_start_us = esp_timer_get_time();
            ESP_LOGI(TAG, "IR: Auto-off timer set to %d hour(s)", g_ctx.auto_off_hours);
        }
        buzzer_queue_beep(&g_ctx, g_ctx.auto_off_hours / 3);
        xSemaphoreGive(g_ctx.mutex);
        break;

    case IR_CMD_TIMER_DOWN:
        /* Timer cycle down: OFF -> 12 -> 9 -> 6 -> 3 -> OFF */
        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        if (g_ctx.auto_off_hours <= 0) {
            g_ctx.auto_off_hours = 12;
            g_ctx.auto_off_start_us = esp_timer_get_time();
            ESP_LOGI(TAG, "IR: Auto-off timer set to 12 hour(s)");
        } else {
            g_ctx.auto_off_hours -= 3;
            if (g_ctx.auto_off_hours == 0) {
                g_ctx.auto_off_start_us = 0;
                ESP_LOGI(TAG, "IR: Auto-off timer DISABLED");
            } else {
                g_ctx.auto_off_start_us = esp_timer_get_time();
                ESP_LOGI(TAG, "IR: Auto-off timer set to %d hour(s)", g_ctx.auto_off_hours);
            }
        }
        buzzer_queue_beep(&g_ctx, g_ctx.auto_off_hours / 3);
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
                g_ctx.state = PANKHA_STATE_BALANCE;
                g_ctx.auto_off_hours = 0;
                g_ctx.auto_off_start_us = 0;
                xSemaphoreGive(g_ctx.mutex);
                relay_set(true);
                dac_mcp4725_set_voltage(0); /* Zero tension for safe tuning */
                ESP_LOGI(TAG, "=== CONFIGURATION MODE ===");
            } else {
                /* Entering Run mode */
                xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
                int spd = g_ctx.current_speed;
                g_ctx.last_interaction_us = esp_timer_get_time(); /* Track activity */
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
    ESP_LOGI(TAG, "Auto-off & Heartbeat task started");
    int heartbeat_cnt = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));  /* Check every second */
        heartbeat_cnt++;

        xSemaphoreTake(g_ctx.mutex, portMAX_DELAY);
        int hours = g_ctx.auto_off_hours;
        int64_t start = g_ctx.auto_off_start_us;
        int64_t last_act = g_ctx.last_interaction_us;
        pankha_state_t state = g_ctx.state;
        int cur_speed = g_ctx.current_speed;
        bool config = g_ctx.config_mode;
        xSemaphoreGive(g_ctx.mutex);

        int64_t now = esp_timer_get_time();

        /* 1. Check Inactivity Timeout (5 mins = 300s) 
         * Specifically for BALANCE state where motor is on but idle.
         * DISABLED in Configuration Mode.
         */
        if (state == PANKHA_STATE_BALANCE && !config) {
            int64_t idle_s = (now - last_act) / 1000000;
            if (idle_s >= 300) {
                ESP_LOGI(TAG, "Inactivity timeout (5 mins) in BALANCE state");
                enter_state_off();
                continue; /* State changed, skip further checks this loop */
            }
        }

        /* 2. Check Auto-off Timer (3, 6, 9, 12 hours) */
        if (hours > 0 && start > 0) {
            int64_t elapsed_s = (now - start) / 1000000;
            if (elapsed_s >= (hours * 3600)) {
                ESP_LOGI(TAG, "Auto-off timer expired (%d hours)", hours);
                enter_state_off();
            }
        }

        /* 3. Periodic Heartbeat Log (Every 2 seconds) */
        if (heartbeat_cnt >= 2) {
            heartbeat_cnt = 0;
            const char *state_str = config ? "CONFIG" :
                                    (state == PANKHA_STATE_OFF) ? "OFF" :
                                    (state == PANKHA_STATE_BALANCE) ? "BALANCE" : "RUNNING";
            
            int64_t idle_s = (state == PANKHA_STATE_BALANCE && !config) ? (now - last_act) / 1000000 : 0;
            int64_t timer_rem_s = (hours > 0) ? (hours * 3600) - ((now - start) / 1000000) : 0;
            if (timer_rem_s < 0) timer_rem_s = 0;
            
            ESP_LOGI("HEARTBEAT", "State: %s | Speed: %d | Timer: %dh (%llds rem) | Idle: %llds | Heap: %lu B",
                     state_str, cur_speed, hours, timer_rem_s, idle_s, 
                     (unsigned long)esp_get_free_heap_size());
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
    configASSERT(g_ctx.mutex);
    configASSERT(g_ctx.waveform_events);
    configASSERT(g_ctx.ir_cmd_queue);
    g_ctx.state          = PANKHA_STATE_OFF;
    g_ctx.config_mode    = false;
    g_ctx.current_speed  = 1;

    /* --- NVS & Settings --- */
    ESP_LOGI(TAG, "Initialising NVS...");
    ESP_ERROR_CHECK(nvs_settings_init());
    settings_load(&g_ctx.settings);

    /* Copy speed profile 1 params to active params */
    g_ctx.pull_time_ms   = g_ctx.settings.speeds[0].pull_ms;
    g_ctx.release_time_ms = g_ctx.settings.speeds[0].release_ms;
    g_ctx.min_amp_pct    = g_ctx.settings.speeds[0].min_amp_pct;
    g_ctx.max_amp_pct    = g_ctx.settings.speeds[0].max_amp_pct;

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

    /* --- Buzzer --- */
    ESP_LOGI(TAG, "Initialising Buzzer...");
    ESP_ERROR_CHECK(buzzer_init(&g_ctx));

    /* --- WiFi SoftAP --- */
    ESP_LOGI(TAG, "Starting WiFi AP...");
    ESP_ERROR_CHECK(wifi_ap_init(WIFI_SSID, WIFI_PASSWORD));

    /* --- DNS Captive Portal --- */
    ESP_LOGI(TAG, "Starting DNS captive portal...");
    ESP_ERROR_CHECK(dns_server_start());

    /* --- Web Server --- */
    ESP_LOGI(TAG, "Starting web server...");
    ESP_ERROR_CHECK(web_server_start(&g_ctx));

    /* --- Startup sequence (Req 1 & 6) ---
     * Initialize hardware to OFF state (Motor OFF, Clutch MIN)
     * and wait 3 seconds before allowing IR interaction.
     */
    ESP_LOGI(TAG, "Initialization: Motor OFF, Clutch MIN (3s guard)...");
    relay_set(false);
    float min_amp = g_ctx.min_amp_pct;
    if (min_amp > 0.0f && min_amp < CLUTCH_SAFE_MIN_PCT) min_amp = CLUTCH_SAFE_MIN_PCT;
    uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * min_amp / 100.0f);
    dac_mcp4725_set_voltage(min_v);
    vTaskDelay(pdMS_TO_TICKS(3000)); 

    /* --- Check initial mode (button state at boot) --- */
    vTaskDelay(pdMS_TO_TICKS(100));
    bool btn_pressed = (gpio_get_level(GPIO_MODE_BUTTON) == 0);
    g_ctx.config_mode = btn_pressed;

    if (g_ctx.config_mode) {
        ESP_LOGI(TAG, "Starting in CONFIGURATION mode");
        enter_state_balance(); /* Config mode uses BALANCE for safety */
    } else {
        ESP_LOGI(TAG, "Starting in OFF mode (Power-on default)");
        enter_state_off();
    }

    /* --- Create FreeRTOS tasks --- */
    xTaskCreatePinnedToCore(waveform_task,    "waveform",     4096, &g_ctx, 10, NULL, 1);
    xTaskCreatePinnedToCore(ir_receiver_task, "ir_receiver",  4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(ir_dispatch_task,  "ir_dispatch",  4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(button_task,      "button",       4096, NULL,    5, NULL, 0);
    xTaskCreatePinnedToCore(config_led_task,  "config_led",   1024, NULL,    2, NULL, 0);
    xTaskCreatePinnedToCore(auto_off_task,    "auto_off",     4096, NULL,    3, NULL, 0);

    /* Waveform will be started by user interaction (IR/Button) */

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  System ready.  Mode: %s",
             g_ctx.config_mode ? "CONFIGURATION" : "RUN");
    ESP_LOGI(TAG, "  WiFi: %s  |  Password: %s", WIFI_SSID, WIFI_PASSWORD);
    ESP_LOGI(TAG, "  Web UI: http://192.168.4.1");
    ESP_LOGI(TAG, "  IR Remote: Dyson (GPIO%d)", GPIO_IR_RECEIVER);
    ESP_LOGI(TAG, "========================================");
}

