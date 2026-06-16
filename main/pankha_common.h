/*
 * pankha_common.h — Shared types, pin definitions, and context struct
 * TVM Pankha Controller — ESP-IDF v5.5.1 Port
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

/* ======================== PIN DEFINITIONS ======================== */
#define GPIO_MODE_BUTTON     0    /* Configuration / Run mode toggle (active LOW, pull-up) */
#define GPIO_BUILTIN_LED     2    /* Config mode blink indicator */
#define GPIO_IR_RECEIVER     15   /* TSOP1738 / VS1838B IR receiver */
#define GPIO_RELAY           17   /* Relay control for 1/2 HP AC motor */
#define GPIO_LED_PULL        18   /* Pull-phase LED indicator */
#define GPIO_I2C_SDA         21   /* MCP4725 I2C SDA */
#define GPIO_I2C_SCL         22   /* MCP4725 I2C SCL */
#define GPIO_LED_RELEASE     23   /* Release-phase LED indicator */
#define GPIO_BUZZER          25   /* Passive buzzer feedback */

#define MCP4725_I2C_ADDR     0x60
#define MAX_DAC_VALUE        4095

/* ======================== WAVEFORM CONSTANTS ======================== */
#define LOG_CURVE_FACTOR     3.0f   /* Logarithmic pull curve sharpness */
#define DECAY_RATE           10.0f  /* Exponential release decay rate */
#define CLUTCH_SAFE_MIN_PCT  5.0f   /* Safety floor to prevent MOSFET burn-out */

/* ======================== CONFIGURATION ======================== */
#define CONFIG_PIN           "1234" /* PIN for web configuration access */

/* ======================== EVENT GROUP BITS ======================== */
#define WAVEFORM_RUN_BIT     (1 << 0)
#define WAVEFORM_RELOAD_BIT  (1 << 1)  /* Signal waveform task to reload params */

/* ======================== TYPES ======================== */

typedef enum {
    PANKHA_STATE_OFF = 0,     /* Relay OFF, DAC = 0, fully powered down */
    PANKHA_STATE_BALANCE,     /* Relay ON, DAC = min amplitude, waveform stopped (idle tension) */
    PANKHA_STATE_RUNNING,     /* Relay ON, DAC generating waveform */
} pankha_state_t;

typedef struct {
    uint32_t pull_ms;
    uint32_t release_ms;
    float    min_amp_pct;
    float    max_amp_pct;
} speed_profile_t;

/* Persistent settings — stored in NVS */
typedef struct {
    float    min_amp_pct;         /* Minimum amplitude percentage (balance tension) */
    float    max_amp_pct;         /* Maximum amplitude percentage */
    uint32_t pull_time_ms;        /* Default pull time (ms) */
    uint32_t release_time_ms;     /* Default release time (ms) */
    speed_profile_t speeds[3];    /* Speed profiles 1-3 */
    int      num_test_cycles;     /* Number of test cycles */
} pankha_settings_t;

/* IR remote command IDs */
typedef enum {
    IR_CMD_NONE = 0,
    IR_CMD_POWER,           /* Toggle: RUNNING→BALANCE→OFF→BALANCE */
    IR_CMD_SPEED_UP,        /* Next speed profile (1→2→3) */
    IR_CMD_SPEED_DOWN,      /* Previous speed profile (3→2→1) */
    IR_CMD_OSCILLATION,     /* Toggle waveform: start / stop */
    IR_CMD_TIMER_UP,        /* Auto-off timer: cycle UP (OFF→1→2→3→OFF) */
    IR_CMD_TIMER_DOWN,      /* Auto-off timer: cycle DOWN (OFF→3→2→1→OFF) */
} ir_command_t;

/* Global application context — shared across all tasks */
typedef struct {
    /* --- System state --- */
    pankha_state_t         state;
    bool                   config_mode;       /* true = Configuration, false = Run */
    int                    current_speed;      /* Active speed profile: 1, 2, or 3 */

    /* --- Active waveform parameters (copied from settings + speed profile) --- */
    uint32_t               pull_time_ms;
    uint32_t               release_time_ms;
    float                  min_amp_pct;
    float                  max_amp_pct;

    /* --- Persistent settings --- */
    pankha_settings_t      settings;

    /* --- Test state --- */
    bool                   test_running;
    int                    current_cycle;

    /* --- Auto-off timer --- */
    int                    auto_off_hours;     /* 0=disabled, 1, 2, or 3 hours */
    int64_t                auto_off_start_us;  /* esp_timer_get_time() when timer was set */
    int64_t                last_interaction_us;/* Last time user interacted with the device */

    /* --- FreeRTOS primitives --- */
    SemaphoreHandle_t      mutex;
    EventGroupHandle_t     waveform_events;
    QueueHandle_t          ir_cmd_queue;       /* Queue of ir_command_t */
    QueueHandle_t          buzzer_queue;       /* Queue of int (beep counts) */
} pankha_ctx_t;

/* ======================== DEFAULT SETTINGS ======================== */

static inline void pankha_settings_defaults(pankha_settings_t *s)
{
    s->min_amp_pct     = 18.0f;
    s->max_amp_pct     = 45.0f;
    s->pull_time_ms    = 1000;
    s->release_time_ms = 1100;

    /* Speed Profile 1 */
    s->speeds[0].pull_ms     = 500;
    s->speeds[0].release_ms  = 500;
    s->speeds[0].min_amp_pct = 18.0f;
    s->speeds[0].max_amp_pct = 45.0f;

    /* Speed Profile 2 */
    s->speeds[1].pull_ms     = 500;
    s->speeds[1].release_ms  = 500;
    s->speeds[1].min_amp_pct = 18.0f;
    s->speeds[1].max_amp_pct = 45.0f;

    /* Speed Profile 3 */
    s->speeds[2].pull_ms     = 500;
    s->speeds[2].release_ms  = 500;
    s->speeds[2].min_amp_pct = 18.0f;
    s->speeds[2].max_amp_pct = 45.0f;

    s->num_test_cycles = 5;
}
/* ======================== STATE MACHINE FUNCTIONS ======================== */
/* These are implemented in main.c and centralize all hardware/software state changes */
void enter_state_off(void);
void enter_state_balance(void);
void enter_state_running(void);
void start_startup_sequence(void);
