/*
 * web_server.c — HTTP server routes and request handlers
 * 3-page architecture: Dashboard, Test, Settings (PIN-protected)
 */
#include "web_server.h"
#include "web_pages.h"
#include "nvs_settings.h"
#include "waveform.h"
#include "dac_mcp4725.h"
#include "gpio_control.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include <string.h>
#include <stdlib.h>
#include "esp_ota_ops.h"
#include "esp_task_wdt.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <sys/param.h>

static const char *TAG = "WEB_SRV";

/* Global context pointer (set at server start) */
static pankha_ctx_t *s_ctx = NULL;

/* ======================== AUTH ======================== */

static char    s_auth_token[12] = {0};   /* Hex token string */
static int64_t s_auth_time      = 0;
#define AUTH_TIMEOUT_US (30LL * 60 * 1000000)  /* 30 min */

static bool validate_token(httpd_req_t *req)
{
    if (s_auth_token[0] == '\0') return false;

    /* Check timeout */
    if ((esp_timer_get_time() - s_auth_time) > AUTH_TIMEOUT_US) {
        s_auth_token[0] = '\0';
        return false;
    }

    char qstr[64], token[16];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) == ESP_OK &&
        httpd_query_key_value(qstr, "token", token, sizeof(token)) == ESP_OK) {
        return strcmp(token, s_auth_token) == 0;
    }
    return false;
}

/* ======================== HELPERS ======================== */

static int read_post_body(httpd_req_t *req, char *buf, size_t buf_len)
{
    int total = req->content_len;
    if (total <= 0 || total >= (int)buf_len) return -1;
    int received = httpd_req_recv(req, buf, total);
    if (received <= 0) return -1;
    buf[received] = '\0';
    return received;
}

static bool get_form_value(const char *body, const char *key, char *out, size_t out_len)
{
    return httpd_query_key_value(body, key, out, out_len) == ESP_OK;
}

static int get_form_int(const char *body, const char *key, int def)
{
    char val[32];
    if (get_form_value(body, key, val, sizeof(val))) return atoi(val);
    return def;
}

static float get_form_float(const char *body, const char *key, float def)
{
    char val[32];
    if (get_form_value(body, key, val, sizeof(val))) return strtof(val, NULL);
    return def;
}

/* ======================== ROUTE HANDLERS ======================== */

/* GET / — Dashboard */
static esp_err_t handle_root(httpd_req_t *req)
{
    web_send_dashboard_page(req, s_ctx);
    return ESP_OK;
}

/* GET /settings — Settings page (PIN-protected) */
static esp_err_t handle_settings_page(httpd_req_t *req)
{
    /* 1. Security Check: Only allow if already in config mode or token is valid */
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool in_cfg = s_ctx->config_mode;
    xSemaphoreGive(s_ctx->mutex);

    if (!in_cfg && !validate_token(req)) {
        httpd_resp_set_status(req, "302 Found");
        httpd_resp_set_hdr(req, "Location", "/");
        httpd_resp_sendstr(req, "Unauthorized");
        return ESP_OK;
    }

    /* 2. Enforce Configuration Mode requirements (Safe slate) */
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->config_mode = true;
    s_ctx->state = PANKHA_STATE_BALANCE;
    s_ctx->auto_off_hours = 0;
    s_ctx->auto_off_start_us = 0;
    s_ctx->last_interaction_us = esp_timer_get_time();
    xSemaphoreGive(s_ctx->mutex);

    waveform_stop(s_ctx);
    relay_set(true);            /* Relay should be ON in config mode */
    dac_mcp4725_set_voltage(0);

    web_send_settings_page(req, s_ctx);
    return ESP_OK;
}

/* POST /auth — PIN validation */
static esp_err_t handle_auth(httpd_req_t *req)
{
    char body[128];
    if (read_post_body(req, body, sizeof(body)) < 0) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false}");
        return ESP_OK;
    }

    char pin[16];
    if (!get_form_value(body, "pin", pin, sizeof(pin))) {
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false}");
        return ESP_OK;
    }

    if (strcmp(pin, CONFIG_PIN) != 0) {
        ESP_LOGW(TAG, "Invalid PIN attempt");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false}");
        return ESP_OK;
    }

    /* Generate token */
    uint32_t rnd = esp_random();
    snprintf(s_auth_token, sizeof(s_auth_token), "%08lx", (unsigned long)rnd);
    s_auth_time = esp_timer_get_time();

    /* Clear timer and switch to Configuration Mode */
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->config_mode = true;
    s_ctx->state = PANKHA_STATE_BALANCE;
    s_ctx->auto_off_hours = 0;
    s_ctx->auto_off_start_us = 0;
    s_ctx->last_interaction_us = esp_timer_get_time();
    xSemaphoreGive(s_ctx->mutex);

    waveform_stop(s_ctx);
    relay_set(true);            /* Relay should be ON in config mode */
    dac_mcp4725_set_voltage(0); /* Release clutch tension */

    char resp[64];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"token\":\"%s\"}", s_auth_token);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);

    ESP_LOGI(TAG, "PIN authenticated: Configuration Mode ENABLED");
    return ESP_OK;
}

/* GET /setspeed?speed=N — Apply speed profile (AJAX) */
static esp_err_t handle_setspeed(httpd_req_t *req)
{
    char qstr[32], val[8];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) != ESP_OK ||
        httpd_query_key_value(qstr, "speed", val, sizeof(val)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing speed");
        return ESP_FAIL;
    }

    int speed = atoi(val);
    if (speed < 1 || speed > 3) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid speed (1-3)");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool was_off = (s_ctx->state == PANKHA_STATE_OFF);
    bool is_config = s_ctx->config_mode;
    s_ctx->last_interaction_us = esp_timer_get_time();
    xSemaphoreGive(s_ctx->mutex);

    waveform_apply_speed(s_ctx, speed);

    if (was_off && !is_config) {
        start_startup_sequence();
        ESP_LOGI(TAG, "Speed %d selected: Starting startup sequence (Balance 10s)", speed);
    }

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    const char *st = (s_ctx->state == PANKHA_STATE_OFF) ? "OFF" :
                     (s_ctx->state == PANKHA_STATE_BALANCE) ? "BALANCE" : "RUNNING";
    xSemaphoreGive(s_ctx->mutex);

    char json[64];
    snprintf(json, sizeof(json), "{\"speed\":%d,\"state\":\"%s\"}", speed, st);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

/* GET /settimer?hours=N — Set auto-off timer (AJAX) */
static esp_err_t handle_settimer(httpd_req_t *req)
{
    char qstr[32], val[8];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) != ESP_OK ||
        httpd_query_key_value(qstr, "hours", val, sizeof(val)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing hours");
        return ESP_FAIL;
    }

    int hours = atoi(val);
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->auto_off_hours = hours;
    s_ctx->auto_off_start_us = (hours > 0) ? esp_timer_get_time() : 0;
    s_ctx->last_interaction_us = esp_timer_get_time();
    xSemaphoreGive(s_ctx->mutex);

    ESP_LOGI(TAG, "Auto-off timer set to %d hours via web", hours);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

/* GET /getstatus — Full system status (AJAX) */
static esp_err_t handle_getstatus(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    pankha_state_t st_enum = s_ctx->state;
    int spd = s_ctx->current_speed;
    bool cfg = s_ctx->config_mode;
    int timer_h = s_ctx->auto_off_hours;
    int64_t timer_start = s_ctx->auto_off_start_us;
    bool test_run = s_ctx->test_running;
    int test_cyc = s_ctx->current_cycle;
    int test_tot = s_ctx->settings.num_test_cycles;
    xSemaphoreGive(s_ctx->mutex);

    int64_t timer_rem = 0;
    if (timer_h > 0 && timer_start > 0) {
        timer_rem = (timer_h * 3600) - ((esp_timer_get_time() - timer_start) / 1000000);
        if (timer_rem < 0) timer_rem = 0;
    }

    bool dac_err = dac_mcp4725_has_error();

    char json[320];
    snprintf(json, sizeof(json),
        "{\"state\":\"%s\",\"speed\":%d,\"config\":%s,"
        "\"timerH\":%d,\"timerRem\":%lld,"
        "\"testRun\":%s,\"testCyc\":%d,\"testTot\":%d,"
        "\"dacErr\":%s}",
        (st_enum == PANKHA_STATE_OFF) ? "OFF" : (st_enum == PANKHA_STATE_BALANCE) ? "BALANCE" : "RUNNING",
        spd, cfg ? "true" : "false",
        timer_h, (long long)timer_rem,
        test_run ? "true" : "false", test_cyc, test_tot,
        dac_err ? "true" : "false");

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

/* POST /savesettings — Save all speed profiles (AJAX, PIN-protected) */
static esp_err_t handle_savesettings(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool in_cfg = s_ctx->config_mode;
    xSemaphoreGive(s_ctx->mutex);

    if (!in_cfg && !validate_token(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Unauthorized");
        return ESP_FAIL;
    }

    char body[512];
    if (read_post_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    const char *pfx[] = {"s1", "s2", "s3"};
    bool valid = true;

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->last_interaction_us = esp_timer_get_time();

    for (int i = 0; i < 3; i++) {
        char key[12];
        snprintf(key, sizeof(key), "%s_pull", pfx[i]);
        int pull = get_form_int(body, key, -1);

        snprintf(key, sizeof(key), "%s_rel", pfx[i]);
        int rel = get_form_int(body, key, -1);

        snprintf(key, sizeof(key), "%s_min", pfx[i]);
        float mina = get_form_float(body, key, -1);

        snprintf(key, sizeof(key), "%s_max", pfx[i]);
        float maxa = get_form_float(body, key, -1);

        if (pull < 10 || pull > 5000 || rel < 10 || rel > 5000 ||
            mina < 0 || maxa <= mina || maxa > 100) {
            valid = false;
            break;
        }

        /* Safety Floor Clamping */
        if (mina > 0.0f && mina < CLUTCH_SAFE_MIN_PCT) mina = CLUTCH_SAFE_MIN_PCT;
        if (maxa > 0.0f && maxa < CLUTCH_SAFE_MIN_PCT) maxa = CLUTCH_SAFE_MIN_PCT;

        s_ctx->settings.speeds[i].pull_ms     = pull;
        s_ctx->settings.speeds[i].release_ms  = rel;
        s_ctx->settings.speeds[i].min_amp_pct = mina;
        s_ctx->settings.speeds[i].max_amp_pct = maxa;
    }

    /* Update active params from current speed profile */
    if (valid) {
        int idx = s_ctx->current_speed - 1;
        if (idx < 0 || idx > 2) idx = 0;
        s_ctx->pull_time_ms   = s_ctx->settings.speeds[idx].pull_ms;
        s_ctx->release_time_ms = s_ctx->settings.speeds[idx].release_ms;
        s_ctx->min_amp_pct    = s_ctx->settings.speeds[idx].min_amp_pct;
        s_ctx->max_amp_pct    = s_ctx->settings.speeds[idx].max_amp_pct;
    }

    xSemaphoreGive(s_ctx->mutex);

    if (!valid) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid values");
        return ESP_FAIL;
    }

    /* Save to NVS (reads settings under its own brief access) */
    settings_save_speeds(&s_ctx->settings);

    /* Signal waveform to reload if running */
    xEventGroupSetBits(s_ctx->waveform_events, WAVEFORM_RELOAD_BIT);

    ESP_LOGI(TAG, "All speed profiles saved");
    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

/* GET /switchmode — Set or toggle config/run mode (AJAX) */
static esp_err_t handle_switchmode(httpd_req_t *req)
{
    char qstr[32], val[16];
    bool target_config;
    
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) == ESP_OK &&
        httpd_query_key_value(qstr, "enable", val, sizeof(val)) == ESP_OK) {
        target_config = (strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
    } else {
        target_config = !s_ctx->config_mode;
    }
    s_ctx->config_mode = target_config;
    xSemaphoreGive(s_ctx->mutex);

    if (target_config) {
        /* Enter Config: Stop waveform, Relay ON, DAC to 0 */
        waveform_stop(s_ctx);
        xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
        s_ctx->state = PANKHA_STATE_BALANCE;
        xSemaphoreGive(s_ctx->mutex);
        relay_set(true);
        dac_mcp4725_set_voltage(0);
    } else {
        /* Exit Config: Set to OFF state (Soft Shutdown) */
        waveform_stop(s_ctx);
        xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
        s_ctx->state = PANKHA_STATE_OFF;
        uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * s_ctx->min_amp_pct / 100.0f);
        xSemaphoreGive(s_ctx->mutex);
        dac_mcp4725_set_voltage(min_v);
        relay_set(false);
    }

    ESP_LOGI(TAG, "Mode switched to %s via web", target_config ? "CONFIG" : "RUN");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, target_config ? "{\"config\":true}" : "{\"config\":false}");
    return ESP_OK;
}

/* ======================== POWER TOGGLE ======================== */

/* GET /powertoggle — Toggle pankha ON/OFF (AJAX) */
static esp_err_t handle_powertoggle(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    pankha_state_t cur = s_ctx->state;
    s_ctx->last_interaction_us = esp_timer_get_time();
    xSemaphoreGive(s_ctx->mutex);

    const char *new_state_str;
    if (cur == PANKHA_STATE_OFF) {
        start_startup_sequence();
        new_state_str = "BALANCE"; /* Immediate UI feedback */
        ESP_LOGI(TAG, "Power toggled ON via web (Startup Seq started)");
    } else {
        enter_state_off();
        new_state_str = "OFF";
        ESP_LOGI(TAG, "Power toggled OFF via web (Soft Shutdown started)");
    }

    char json[48];
    snprintf(json, sizeof(json), "{\"state\":\"%s\"}", new_state_str);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

/* ======================== TEST HANDLER (BUG-4 FIX) ======================== */

static void test_runner_task(void *arg)
{
    int cycles = (int)(intptr_t)arg;
    waveform_run_test(s_ctx, cycles);
    vTaskDelete(NULL);
}

/* GET /testnow?cycles=N — Start test in background task */
static esp_err_t handle_testnow(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool is_config = s_ctx->config_mode;
    bool already_running = s_ctx->test_running;
    xSemaphoreGive(s_ctx->mutex);

    if (!is_config) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Config mode required");
        return ESP_FAIL;
    }
    if (already_running) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Test already running");
        return ESP_FAIL;
    }

    /* Parse all test parameters from query string */
    int cycles = 5;
    float t_min = -1.0f, t_max = -1.0f;
    int t_pull = -1, t_rel = -1;

    char qstr[128], val[16];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) == ESP_OK) {
        if (httpd_query_key_value(qstr, "cycles", val, sizeof(val)) == ESP_OK) {
            cycles = atoi(val);
            if (cycles < 1) cycles = 1;
            if (cycles > 20) cycles = 20;
        }
        if (httpd_query_key_value(qstr, "pull", val, sizeof(val)) == ESP_OK) {
            t_pull = atoi(val);
            if (t_pull < 10) t_pull = 10;
            if (t_pull > 5000) t_pull = 5000;
        }
        if (httpd_query_key_value(qstr, "rel", val, sizeof(val)) == ESP_OK) {
            t_rel = atoi(val);
            if (t_rel < 10) t_rel = 10;
            if (t_rel > 5000) t_rel = 5000;
        }
        if (httpd_query_key_value(qstr, "min", val, sizeof(val)) == ESP_OK) {
            t_min = strtof(val, NULL);
        }
        if (httpd_query_key_value(qstr, "max", val, sizeof(val)) == ESP_OK) {
            t_max = strtof(val, NULL);
        }
    }

    /* Apply test parameters to active waveform context */
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->settings.num_test_cycles = cycles;

    if (t_pull > 0)   s_ctx->pull_time_ms   = (uint32_t)t_pull;
    if (t_rel > 0)    s_ctx->release_time_ms = (uint32_t)t_rel;
    if (t_min >= 0.0f) {
        if (t_min > 0.0f && t_min < CLUTCH_SAFE_MIN_PCT) t_min = CLUTCH_SAFE_MIN_PCT;
        s_ctx->min_amp_pct = t_min;
    }
    if (t_max >= 0.0f) {
        if (t_max > 0.0f && t_max < CLUTCH_SAFE_MIN_PCT) t_max = CLUTCH_SAFE_MIN_PCT;
        s_ctx->max_amp_pct = t_max;
    }

    ESP_LOGI(TAG, "Test params: pull=%lums rel=%lums min=%.1f%% max=%.1f%% cycles=%d",
             (unsigned long)s_ctx->pull_time_ms, (unsigned long)s_ctx->release_time_ms,
             s_ctx->min_amp_pct, s_ctx->max_amp_pct, cycles);
    xSemaphoreGive(s_ctx->mutex);

    /* Spawn test in a separate task so HTTP response isn't blocked */
    xTaskCreate(test_runner_task, "test_run", 4096,
                (void *)(intptr_t)cycles, 5, NULL);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");

    ESP_LOGI(TAG, "Test started: %d cycles (background task)", cycles);
    return ESP_OK;
}

/* POST /setamplitude — Apply min/max amplitude immediately (PIN-protected) */
static esp_err_t handle_setamplitude(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool in_cfg = s_ctx->config_mode;
    xSemaphoreGive(s_ctx->mutex);

    if (!in_cfg && !validate_token(req)) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Unauthorized");
        return ESP_FAIL;
    }

    char body[128];
    if (read_post_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid body");
        return ESP_FAIL;
    }

    float mina = get_form_float(body, "min", -1.0f);
    float maxa = get_form_float(body, "max", -1.0f);

    if (mina < 0 || maxa <= mina || maxa > 100.0f) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid amplitude values");
        return ESP_FAIL;
    }

    /* Safety Floor Clamping */
    if (mina > 0.0f && mina < CLUTCH_SAFE_MIN_PCT) mina = CLUTCH_SAFE_MIN_PCT;
    if (maxa > 0.0f && maxa < CLUTCH_SAFE_MIN_PCT) maxa = CLUTCH_SAFE_MIN_PCT;

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->min_amp_pct = mina;
    s_ctx->max_amp_pct = maxa;
    s_ctx->last_interaction_us = esp_timer_get_time();
    /* Also update active speed profile */
    int idx = s_ctx->current_speed - 1;
    if (idx >= 0 && idx <= 2) {
        s_ctx->settings.speeds[idx].min_amp_pct = mina;
        s_ctx->settings.speeds[idx].max_amp_pct = maxa;
    }
    xSemaphoreGive(s_ctx->mutex);

    /* Signal waveform to reload with new amplitude */
    xEventGroupSetBits(s_ctx->waveform_events, WAVEFORM_RELOAD_BIT);

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    pankha_state_t cur_state = s_ctx->state;
    xSemaphoreGive(s_ctx->mutex);

    if (cur_state == PANKHA_STATE_BALANCE) {
        uint16_t v = (uint16_t)(MAX_DAC_VALUE * mina / 100.0f);
        dac_mcp4725_set_voltage(v);
        ESP_LOGI(TAG, "Balance tension applied immediately: %u (%.1f%%)", v, mina);
    }

    ESP_LOGI(TAG, "Amplitude set: min=%.1f%% max=%.1f%%", mina, maxa);
    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

/* GET /teststatus — Poll test progress (AJAX) */
static esp_err_t handle_teststatus(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool running = s_ctx->test_running;
    int cycle    = s_ctx->current_cycle;
    int total    = s_ctx->settings.num_test_cycles;
    xSemaphoreGive(s_ctx->mutex);

    char json[96];
    snprintf(json, sizeof(json),
        "{\"running\":%s,\"currentCycle\":%d,\"totalCycles\":%d}",
        running ? "true" : "false", cycle, total);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

/* ======================== CAPTIVE PORTAL ======================== */

static esp_err_t handle_captive_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_sendstr(req, "Redirecting to TVM Pankha Controller...");
    return ESP_OK;
}

static esp_err_t handle_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_sendstr(req, "");
    return ESP_OK;
}

static esp_err_t handle_wildcard(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_sendstr(req, "Redirecting...");
    return ESP_OK;
}

/* ======================== OTA UPDATE ======================== */

static esp_err_t handle_ota_update(httpd_req_t *req)
{
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);

    if (update_partition == NULL) {
        ESP_LOGE(TAG, "No OTA partition found");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Starting OTA update to partition: %s", update_partition->label);

    esp_task_wdt_add(NULL);

    esp_err_t err = esp_ota_begin(update_partition, OTA_WITH_SEQUENTIAL_WRITES, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed (%s)", esp_err_to_name(err));
        esp_task_wdt_delete(NULL);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA Begin Failed");
        return ESP_FAIL;
    }

    char buf[1024];
    int received = 0;
    int remaining = req->content_len;

    while (remaining > 0) {
        esp_task_wdt_reset();

        if ((received = httpd_req_recv(req, buf, MIN(remaining, sizeof(buf)))) <= 0) {
            if (received == HTTPD_SOCK_ERR_TIMEOUT) continue;
            ESP_LOGE(TAG, "OTA Receive failed");
            esp_ota_end(ota_handle);
            esp_task_wdt_delete(NULL);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Receive Failed");
            return ESP_FAIL;
        }

        err = esp_ota_write(ota_handle, buf, received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed (%s)", esp_err_to_name(err));
            esp_ota_end(ota_handle);
            esp_task_wdt_delete(NULL);
            return ESP_FAIL;
        }
        remaining -= received;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed (%s)", esp_err_to_name(err));
        esp_task_wdt_delete(NULL);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA End Failed");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed (%s)", esp_err_to_name(err));
        esp_task_wdt_delete(NULL);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set Boot Failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA update successful! Rebooting...");
    httpd_resp_sendstr(req, "Update successful. Rebooting...");

    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_task_wdt_delete(NULL);
    esp_restart();

    return ESP_OK;
}

/* ======================== SERVER STARTUP ======================== */

esp_err_t web_server_start(pankha_ctx_t *ctx)
{
    s_ctx = ctx;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_uri_handlers = 24;
    config.lru_purge_enable = true;

    httpd_handle_t server = NULL;
    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTP server: %s", esp_err_to_name(ret));
        return ret;
    }

    const httpd_uri_t routes[] = {
        /* Main pages */
        { .uri = "/",                .method = HTTP_GET,  .handler = handle_root },
        { .uri = "/settings",        .method = HTTP_GET,  .handler = handle_settings_page },
        /* API endpoints */
        { .uri = "/auth",            .method = HTTP_POST, .handler = handle_auth },
        { .uri = "/setspeed",        .method = HTTP_GET,  .handler = handle_setspeed },
        { .uri = "/getstatus",       .method = HTTP_GET,  .handler = handle_getstatus },
        { .uri = "/savesettings",    .method = HTTP_POST, .handler = handle_savesettings },
        { .uri = "/setamplitude",    .method = HTTP_POST, .handler = handle_setamplitude },
        { .uri = "/powertoggle",     .method = HTTP_GET,  .handler = handle_powertoggle },
        { .uri = "/settimer",        .method = HTTP_GET,  .handler = handle_settimer },
        { .uri = "/switchmode",      .method = HTTP_POST, .handler = handle_switchmode },
        { .uri = "/testnow",         .method = HTTP_GET,  .handler = handle_testnow },
        { .uri = "/teststatus",      .method = HTTP_GET,  .handler = handle_teststatus },
        { .uri = "/update",          .method = HTTP_POST, .handler = handle_ota_update },
        /* Static */
        { .uri = "/favicon.ico",         .method = HTTP_GET, .handler = handle_favicon },
        /* Captive portal probes */
        { .uri = "/generate204",         .method = HTTP_GET, .handler = handle_captive_redirect },
        { .uri = "/generate_204",        .method = HTTP_GET, .handler = handle_captive_redirect },
        { .uri = "/mtuprobe",            .method = HTTP_GET, .handler = handle_captive_redirect },
        { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_captive_redirect },
        { .uri = "/connecttest.txt",     .method = HTTP_GET, .handler = handle_captive_redirect },
        { .uri = "/canonical.html",      .method = HTTP_GET, .handler = handle_captive_redirect },
        /* Wildcard fallback */
        { .uri = "/*",                   .method = HTTP_GET, .handler = handle_wildcard },
    };

    for (int i = 0; i < (int)(sizeof(routes) / sizeof(routes[0])); i++) {
        httpd_register_uri_handler(server, &routes[i]);
    }

    ESP_LOGI(TAG, "HTTP server started with %d routes", (int)(sizeof(routes) / sizeof(routes[0])));
    return ESP_OK;
}
