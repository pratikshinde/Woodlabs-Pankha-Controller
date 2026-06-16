/*
 * waveform.c — Pull/release waveform engine
 * Ported from Arduino: logarithmic pull + exponential decay release
 */
#include "waveform.h"
#include "dac_mcp4725.h"
#include "gpio_control.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <math.h>

static const char *TAG = "WAVEFORM";

/* ---------- Voltage calculation curves ---------- */

static uint16_t calc_pull_voltage(float progress, uint16_t min_v, uint16_t max_v)
{
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;

    /* Logarithmic rise: (1 - e^(-k*t)) / (1 - e^(-k)) */
    float k = LOG_CURVE_FACTOR;
    float curve = (1.0f - expf(-k * progress)) / (1.0f - expf(-k));
    return min_v + (uint16_t)((float)(max_v - min_v) * curve);
}

static uint16_t calc_release_voltage(float progress, uint16_t min_v, uint16_t max_v)
{
    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;

    /* Exponential decay: e^(-k*t), normalized to reach 0 at t=1 */
    float decay = expf(-DECAY_RATE * progress);
    float norm  = (decay - expf(-DECAY_RATE)) / (1.0f - expf(-DECAY_RATE));
    return min_v + (uint16_t)((float)(max_v - min_v) * norm);
}

/* ---------- Helpers to read waveform params under mutex ---------- */

typedef struct {
    uint32_t pull_us;
    uint32_t release_us;
    uint16_t min_v;
    uint16_t max_v;
} wf_params_t;

static void load_params(pankha_ctx_t *ctx, wf_params_t *p)
{
    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    p->pull_us    = ctx->pull_time_ms * 1000;
    p->release_us = ctx->release_time_ms * 1000;
    
    float min_amp = ctx->min_amp_pct;
    float max_amp = ctx->max_amp_pct;

    /* Safety Floor Clamping */
    if (min_amp > 0.0f && min_amp < CLUTCH_SAFE_MIN_PCT) min_amp = CLUTCH_SAFE_MIN_PCT;
    if (max_amp > 0.0f && max_amp < CLUTCH_SAFE_MIN_PCT) max_amp = CLUTCH_SAFE_MIN_PCT;

    p->min_v      = (uint16_t)(MAX_DAC_VALUE * min_amp / 100.0f);
    p->max_v      = (uint16_t)(MAX_DAC_VALUE * max_amp / 100.0f);
    xSemaphoreGive(ctx->mutex);
}

/* ---------- Check if waveform should keep running ---------- */

static bool is_running(pankha_ctx_t *ctx)
{
    return (xEventGroupGetBits(ctx->waveform_events) & WAVEFORM_RUN_BIT) != 0;
}

static bool needs_reload(pankha_ctx_t *ctx)
{
    EventBits_t bits = xEventGroupGetBits(ctx->waveform_events);
    if (bits & WAVEFORM_RELOAD_BIT) {
        xEventGroupClearBits(ctx->waveform_events, WAVEFORM_RELOAD_BIT);
        return true;
    }
    return false;
}

/* ---------- Single pull-release cycle ---------- */

static bool run_one_cycle(pankha_ctx_t *ctx, const wf_params_t *p)
{
    /* --- PULL PHASE --- */
    led_pull_set(true);
    led_release_set(false);

    int64_t start = esp_timer_get_time();
    while (1) {
        if (!is_running(ctx)) return false;

        int64_t elapsed = esp_timer_get_time() - start;
        if (elapsed >= (int64_t)p->pull_us) {
            dac_mcp4725_set_voltage(p->max_v);
            break;
        }
        float prog = (float)elapsed / (float)p->pull_us;
        dac_mcp4725_set_voltage(calc_pull_voltage(prog, p->min_v, p->max_v));
    }

    /* --- RELEASE PHASE --- */
    led_pull_set(false);
    led_release_set(true);

    start = esp_timer_get_time();
    while (1) {
        if (!is_running(ctx)) return false;

        int64_t elapsed = esp_timer_get_time() - start;
        if (elapsed >= (int64_t)p->release_us) {
            dac_mcp4725_set_voltage(p->min_v);
            break;
        }
        float prog = (float)elapsed / (float)p->release_us;
        dac_mcp4725_set_voltage(calc_release_voltage(prog, p->min_v, p->max_v));
    }

    led_release_set(false);
    return true;  /* cycle completed */
}

/* ---------- FreeRTOS Task ---------- */

void waveform_task(void *arg)
{
    pankha_ctx_t *ctx = (pankha_ctx_t *)arg;
    wf_params_t params;

    ESP_LOGI(TAG, "Waveform task started");

    while (1) {
        /* Block until RUN bit is set */
        xEventGroupWaitBits(ctx->waveform_events, WAVEFORM_RUN_BIT,
                            pdFALSE, pdTRUE, portMAX_DELAY);

        /* Load current parameters */
        load_params(ctx, &params);
        ESP_LOGI(TAG, "Waveform running: pull=%luus rel=%luus min=%u max=%u",
                 (unsigned long)params.pull_us, (unsigned long)params.release_us,
                 params.min_v, params.max_v);

        /* Continuous waveform generation loop */
        while (is_running(ctx)) {
            /* Check if params need reloading (speed change mid-run) */
            if (needs_reload(ctx)) {
                load_params(ctx, &params);
                ESP_LOGI(TAG, "Params reloaded: pull=%luus rel=%luus max=%u",
                         (unsigned long)params.pull_us, (unsigned long)params.release_us,
                         params.max_v);
            }

            run_one_cycle(ctx, &params);
        }

        /* Waveform stopped — go to idle */
        led_pull_set(false);
        led_release_set(false);
        
        xSemaphoreTake(ctx->mutex, portMAX_DELAY);
        bool in_cfg = ctx->config_mode;
        uint16_t target_v = in_cfg ? 0 : params.min_v;
        xSemaphoreGive(ctx->mutex);
        
        dac_mcp4725_set_voltage(target_v);
        ESP_LOGI(TAG, "Waveform stopped, DAC at %u %s", target_v, in_cfg ? "(Config Mode)" : "");
    }
}

/* ---------- Public API ---------- */

void waveform_start(pankha_ctx_t *ctx)
{
    ESP_LOGI(TAG, "Starting waveform");
    xEventGroupSetBits(ctx->waveform_events, WAVEFORM_RUN_BIT);
}

void waveform_stop(pankha_ctx_t *ctx)
{
    ESP_LOGI(TAG, "Stopping waveform");
    xEventGroupClearBits(ctx->waveform_events, WAVEFORM_RUN_BIT);
}

void waveform_apply_speed(pankha_ctx_t *ctx, int profile)
{
    if (profile < 1 || profile > 3) profile = 1;
    int idx = profile - 1;

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    ctx->current_speed    = profile;
    ctx->pull_time_ms     = ctx->settings.speeds[idx].pull_ms;
    ctx->release_time_ms  = ctx->settings.speeds[idx].release_ms;
    ctx->min_amp_pct      = ctx->settings.speeds[idx].min_amp_pct;
    ctx->max_amp_pct      = ctx->settings.speeds[idx].max_amp_pct;
    /* min_amp_pct is now per-profile */
    xSemaphoreGive(ctx->mutex);

    /* Signal waveform task to reload params (if running) */
    xEventGroupSetBits(ctx->waveform_events, WAVEFORM_RELOAD_BIT);

    ESP_LOGI(TAG, "Speed profile %d applied: pull=%lums rel=%lums amp=%.1f%%",
             profile,
             (unsigned long)ctx->settings.speeds[idx].pull_ms,
             (unsigned long)ctx->settings.speeds[idx].release_ms,
             ctx->settings.speeds[idx].max_amp_pct);
}

void waveform_run_test(pankha_ctx_t *ctx, int num_cycles)
{
    wf_params_t params;
    load_params(ctx, &params);

    ESP_LOGI(TAG, "Running %d test cycles", num_cycles);

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    ctx->test_running = true;
    ctx->current_cycle = 0;
    xSemaphoreGive(ctx->mutex);

    for (int i = 0; i < num_cycles; i++) {
        xSemaphoreTake(ctx->mutex, portMAX_DELAY);
        ctx->current_cycle = i + 1;
        bool still_config = ctx->config_mode;
        bool still_test = ctx->test_running;
        xSemaphoreGive(ctx->mutex);

        if (!still_config || !still_test) {
            ESP_LOGW(TAG, "Test interrupted at cycle %d", i + 1);
            break;
        }

        ESP_LOGI(TAG, "Test cycle %d/%d", i + 1, num_cycles);

        /* Run one pull-release cycle inline (blocking) */
        /* -- Pull phase -- */
        led_pull_set(true);
        led_release_set(false);
        int64_t start = esp_timer_get_time();
        while (1) {
            int64_t elapsed = esp_timer_get_time() - start;
            if (elapsed >= (int64_t)params.pull_us) {
                dac_mcp4725_set_voltage(params.max_v);
                break;
            }
            float prog = (float)elapsed / (float)params.pull_us;
            dac_mcp4725_set_voltage(calc_pull_voltage(prog, params.min_v, params.max_v));
            vTaskDelay(1);
        }

        /* -- Release phase -- */
        led_pull_set(false);
        led_release_set(true);
        start = esp_timer_get_time();
        while (1) {
            int64_t elapsed = esp_timer_get_time() - start;
            if (elapsed >= (int64_t)params.release_us) {
                dac_mcp4725_set_voltage(params.min_v);
                break;
            }
            float prog = (float)elapsed / (float)params.release_us;
            dac_mcp4725_set_voltage(calc_release_voltage(prog, params.min_v, params.max_v));
            vTaskDelay(1);
        }

        led_release_set(false);
    }

    /* Done */
    dac_mcp4725_set_voltage(params.min_v);
    led_pull_set(false);
    led_release_set(false);

    xSemaphoreTake(ctx->mutex, portMAX_DELAY);
    ctx->test_running = false;
    xSemaphoreGive(ctx->mutex);

    ESP_LOGI(TAG, "Test complete (%d cycles)", num_cycles);
}
