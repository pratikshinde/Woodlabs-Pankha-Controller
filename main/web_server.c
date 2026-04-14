/*
 * web_server.c — HTTP server routes and request handlers
 * Ported from Arduino ESPAsyncWebServer to ESP-IDF esp_http_server.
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
#include <sys/param.h>  /* For MIN */

static const char *TAG = "WEB_SRV";

/* Global context pointer (set at server start) */
static pankha_ctx_t *s_ctx = NULL;

/* ======================== HELPERS ======================== */

/* Read POST body into a buffer. Returns length read, or -1 on error. */
static int read_post_body(httpd_req_t *req, char *buf, size_t buf_len)
{
    int total = req->content_len;
    if (total <= 0 || total >= (int)buf_len) {
        return -1;
    }
    int received = httpd_req_recv(req, buf, total);
    if (received <= 0) return -1;
    buf[received] = '\0';
    return received;
}

/* Extract a key's value from URL-encoded form data (key=val&key2=val2). */
static bool get_form_value(const char *body, const char *key, char *out, size_t out_len)
{
    return httpd_query_key_value(body, key, out, out_len) == ESP_OK;
}

static int get_form_int(const char *body, const char *key, int def)
{
    char val[32];
    if (get_form_value(body, key, val, sizeof(val))) {
        return atoi(val);
    }
    return def;
}

static float get_form_float(const char *body, const char *key, float def)
{
    char val[32];
    if (get_form_value(body, key, val, sizeof(val))) {
        return strtof(val, NULL);
    }
    return def;
}

/* ======================== ROUTE HANDLERS ======================== */

/* GET / — Dashboard (config mode) or Run mode page */
static esp_err_t handle_root(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool is_config = s_ctx->config_mode;
    xSemaphoreGive(s_ctx->mutex);

    if (is_config) {
        web_send_home_page(req, s_ctx);
    } else {
        web_send_run_page(req, s_ctx);
    }
    return ESP_OK;
}

/* GET /waveform — Waveform settings page */
static esp_err_t handle_waveform_get(httpd_req_t *req)
{
    web_send_waveform_page(req, s_ctx);
    return ESP_OK;
}

/* POST /savewaveform — Save waveform settings */
static esp_err_t handle_savewaveform(httpd_req_t *req)
{
    char body[512];
    if (read_post_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_FAIL;
    }

    int pull   = get_form_int(body, "pull_time", -1);
    int rel    = get_form_int(body, "release_time", -1);
    float mina = get_form_float(body, "min_amp", -1);
    float maxa = get_form_float(body, "max_amp", -1);
    int cycles = get_form_int(body, "num_cycles", -1);

    /* Validate */
    if (pull < 10 || pull > 5000 || rel < 10 || rel > 5000 ||
        mina < 0 || maxa <= mina || maxa > 100 || cycles < 1 || cycles > 10) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid parameter values");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->settings.pull_time_ms    = pull;
    s_ctx->settings.release_time_ms = rel;
    s_ctx->settings.min_amp_pct     = mina;
    s_ctx->settings.max_amp_pct     = maxa;
    s_ctx->settings.num_test_cycles = cycles;

    /* Update active params */
    s_ctx->pull_time_ms  = pull;
    s_ctx->release_time_ms = rel;
    s_ctx->min_amp_pct   = mina;
    s_ctx->max_amp_pct   = maxa;
    xSemaphoreGive(s_ctx->mutex);

    settings_save_dac(&s_ctx->settings);

    ESP_LOGI(TAG, "Waveform saved: pull=%d rel=%d min=%.1f max=%.1f cyc=%d",
             pull, rel, mina, maxa, cycles);

    web_send_success_page(req, "Settings Saved",
                          "Waveform settings have been updated successfully.",
                          "/waveform");
    return ESP_OK;
}

/* GET /speed — Speed settings page */
static esp_err_t handle_speed_get(httpd_req_t *req)
{
    web_send_speed_page(req, s_ctx);
    return ESP_OK;
}

/* POST /savespeed — Save speed profiles */
static esp_err_t handle_savespeed(httpd_req_t *req)
{
    char body[512];
    if (read_post_body(req, body, sizeof(body)) < 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request body");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);

    const char *prefixes[] = {"s1", "s2", "s3"};
    bool valid = true;

    for (int i = 0; i < 3; i++) {
        char key[16];
        snprintf(key, sizeof(key), "%s_pull", prefixes[i]);
        int p = get_form_int(body, key, -1);

        snprintf(key, sizeof(key), "%s_release", prefixes[i]);
        int r = get_form_int(body, key, -1);

        snprintf(key, sizeof(key), "%s_max_amp", prefixes[i]);
        float a = get_form_float(body, key, -1);

        if (p < 10 || p > 5000 || r < 10 || r > 5000 || a < 0 || a > 100) {
            valid = false;
            break;
        }

        s_ctx->settings.speeds[i].pull_ms    = p;
        s_ctx->settings.speeds[i].release_ms = r;
        s_ctx->settings.speeds[i].max_amp_pct = a;
    }

    xSemaphoreGive(s_ctx->mutex);

    if (!valid) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid speed values");
        return ESP_FAIL;
    }

    settings_save_speeds(&s_ctx->settings);

    ESP_LOGI(TAG, "Speed profiles saved");
    for (int i = 0; i < 3; i++) {
        ESP_LOGI(TAG, "  Speed %d: pull=%lu rel=%lu amp=%.1f",
                 i + 1,
                 (unsigned long)s_ctx->settings.speeds[i].pull_ms,
                 (unsigned long)s_ctx->settings.speeds[i].release_ms,
                 s_ctx->settings.speeds[i].max_amp_pct);
    }

    web_send_success_page(req, "Speed Settings Saved",
                          "Speed profiles have been updated successfully.",
                          "/speed");
    return ESP_OK;
}

/* GET /setspeed?speed=N — Apply speed profile (AJAX) */
static esp_err_t handle_setspeed(httpd_req_t *req)
{
    char qstr[32];
    char val[8];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) != ESP_OK ||
        httpd_query_key_value(qstr, "speed", val, sizeof(val)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing speed parameter");
        return ESP_FAIL;
    }

    int speed = atoi(val);
    if (speed < 1 || speed > 3) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid speed (1-3)");
        return ESP_FAIL;
    }

    waveform_apply_speed(s_ctx, speed);

    char resp[64];
    snprintf(resp, sizeof(resp), "Speed Profile %d applied", speed);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* GET /getcurrentspeed — Return current speed number (AJAX) */
static esp_err_t handle_getcurrentspeed(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    int speed = s_ctx->current_speed;
    xSemaphoreGive(s_ctx->mutex);

    char resp[8];
    snprintf(resp, sizeof(resp), "%d", speed);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* GET /switchmode — Toggle config/run mode */
static esp_err_t handle_switchmode(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->config_mode = !s_ctx->config_mode;
    bool is_config = s_ctx->config_mode;

    if (is_config) {
        /* Entering config mode — stop waveform */
        xSemaphoreGive(s_ctx->mutex);
        waveform_stop(s_ctx);
        xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
        uint16_t min_v = (uint16_t)(MAX_DAC_VALUE * s_ctx->min_amp_pct / 100.0f);
        xSemaphoreGive(s_ctx->mutex);
        dac_mcp4725_set_voltage(min_v);
        s_ctx->state = PANKHA_STATE_BALANCE;
    } else {
        /* Entering run mode — apply speed profile and start */
        int spd = s_ctx->current_speed;
        xSemaphoreGive(s_ctx->mutex);
        waveform_apply_speed(s_ctx, spd > 0 ? spd : 1);
        waveform_start(s_ctx);
        s_ctx->state = PANKHA_STATE_RUNNING;
    }

    ESP_LOGI(TAG, "Mode switched to %s via web", is_config ? "CONFIG" : "RUN");

    /* Redirect to root */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_sendstr(req, "Redirecting...");
    return ESP_OK;
}

/* GET /testnow — Start test cycles */
static esp_err_t handle_testnow(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool is_config = s_ctx->config_mode;
    int cycles = s_ctx->settings.num_test_cycles;
    xSemaphoreGive(s_ctx->mutex);

    if (!is_config) {
        httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Tests only run in Configuration Mode");
        return ESP_FAIL;
    }

    /* Run test in a separate task to avoid blocking the HTTP handler */
    /* For simplicity, run inline — HTTP response sent first */
    web_send_success_page(req, "Test Started",
                          "Running test cycles. Check serial log for progress.",
                          "/waveform");

    /* Start test (blocking, but HTTP response already sent) */
    waveform_run_test(s_ctx, cycles);
    return ESP_OK;
}

/* GET /teststatus — Return test status as JSON (AJAX) */
static esp_err_t handle_teststatus(httpd_req_t *req)
{
    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    bool running = s_ctx->test_running;
    int cycle    = s_ctx->current_cycle;
    int total    = s_ctx->settings.num_test_cycles;
    xSemaphoreGive(s_ctx->mutex);

    char json[128];
    snprintf(json, sizeof(json),
        "{\"running\":%s,\"currentCycle\":%d,\"totalCycles\":%d}",
        running ? "true" : "false", cycle, total);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

/* GET /setminamp?value=X — Set DAC to min amplitude immediately (AJAX) */
static esp_err_t handle_setminamp(httpd_req_t *req)
{
    char qstr[32], val[16];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) != ESP_OK ||
        httpd_query_key_value(qstr, "value", val, sizeof(val)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing value");
        return ESP_FAIL;
    }

    float amp = strtof(val, NULL);
    if (amp < 0 || amp > 100) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid value (0-100)");
        return ESP_FAIL;
    }

    uint16_t dac_val = (uint16_t)(MAX_DAC_VALUE * amp / 100.0f);
    dac_mcp4725_set_voltage(dac_val);

    ESP_LOGI(TAG, "Min amplitude set to %.1f%% (DAC=%u)", amp, dac_val);

    char resp[64];
    snprintf(resp, sizeof(resp), "Minimum amplitude set to %.1f%%", amp);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/* GET /saveminamp?value=X — Save min amplitude to NVS (AJAX) */
static esp_err_t handle_saveminamp(httpd_req_t *req)
{
    char qstr[32], val[16];
    if (httpd_req_get_url_query_str(req, qstr, sizeof(qstr)) != ESP_OK ||
        httpd_query_key_value(qstr, "value", val, sizeof(val)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing value");
        return ESP_FAIL;
    }

    float amp = strtof(val, NULL);

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    float max_amp = s_ctx->settings.max_amp_pct;
    xSemaphoreGive(s_ctx->mutex);

    if (amp < 0 || amp >= max_amp) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid (must be < max amp)");
        return ESP_FAIL;
    }

    xSemaphoreTake(s_ctx->mutex, portMAX_DELAY);
    s_ctx->settings.min_amp_pct = amp;
    s_ctx->min_amp_pct = amp;
    xSemaphoreGive(s_ctx->mutex);

    settings_save_dac(&s_ctx->settings);

    ESP_LOGI(TAG, "Min amplitude saved: %.1f%%", amp);

    char resp[64];
    snprintf(resp, sizeof(resp), "Minimum amplitude saved as %.1f%%", amp);
    httpd_resp_sendstr(req, resp);
    return ESP_OK;
}

/*
 * Captive portal detection endpoints.
 *
 * Mobile OSes probe specific URLs when connecting to a new WiFi AP.
 * If the response is unexpected, the OS opens a captive portal popup.
 *
 * Known probes:
 *   Android / Chrome: GET /generate204       (no underscore — our previous bug!)
 *   Android NCSI:     GET /generate_204       (older Android)
 *   Android MTU:      GET /mtuprobe
 *   iOS / macOS:      GET /hotspot-detect.html
 *   Windows:          GET /connecttest.txt
 *   Firefox:          GET /canonical.html
 *   Chrome (signed):  GET /time/1/current?... (wildcard needed)
 *   Any unknown:      wildcard fallback
 *
 * Strategy: for portal probes, redirect 302 → http://192.168.4.1/
 *           for /favicon.ico, return an empty 204 to suppress browser warnings.
 */
static esp_err_t handle_captive_redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_sendstr(req, "Redirecting to TVM Pankha Controller...");
    return ESP_OK;
}

/* Return 204 No Content for favicon — stops browser from hammering the log */
static esp_err_t handle_favicon(httpd_req_t *req)
{
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_sendstr(req, "");
    return ESP_OK;
}

/*
 * Wildcard fallback — catches any URL not matched by the routes above.
 * Most remaining hits are OS connectivity-check probes (e.g. Google /time/).
 * Redirect them all to the portal root.
 */
static esp_err_t handle_wildcard(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    httpd_resp_sendstr(req, "Redirecting...");
    return ESP_OK;
}

/* ======================== OTA UPDATE HANDLER ======================== */

static esp_err_t handle_ota_update(httpd_req_t *req)
{
    esp_ota_handle_t ota_handle = 0;
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);

    if (update_partition == NULL) {
        ESP_LOGE(TAG, "No OTA partition found");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition found");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Starting OTA update to partition: %s", update_partition->label);

    /* Subscribe current task to WDT so we can feed it during slow network transfers */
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
        esp_task_wdt_reset(); /* Feed watchdog */

        if ((received = httpd_req_recv(req, buf, MIN(remaining, sizeof(buf)))) <= 0) {
            if (received == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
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
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set Boot Partition Failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OTA update successful! Rebooting...");
    httpd_resp_sendstr(req, "Update successful. Device is rebooting...");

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

    /* Register named route handlers */
    const httpd_uri_t routes[] = {
        { .uri = "/",               .method = HTTP_GET,  .handler = handle_root },
        { .uri = "/waveform",       .method = HTTP_GET,  .handler = handle_waveform_get },
        { .uri = "/savewaveform",   .method = HTTP_POST, .handler = handle_savewaveform },
        { .uri = "/speed",          .method = HTTP_GET,  .handler = handle_speed_get },
        { .uri = "/savespeed",      .method = HTTP_POST, .handler = handle_savespeed },
        { .uri = "/setspeed",       .method = HTTP_GET,  .handler = handle_setspeed },
        { .uri = "/getcurrentspeed",.method = HTTP_GET,  .handler = handle_getcurrentspeed },
        { .uri = "/switchmode",     .method = HTTP_GET,  .handler = handle_switchmode },
        { .uri = "/testnow",        .method = HTTP_GET,  .handler = handle_testnow },
        { .uri = "/teststatus",     .method = HTTP_GET,  .handler = handle_teststatus },
        { .uri = "/setminamp",      .method = HTTP_GET,  .handler = handle_setminamp },
        { .uri = "/saveminamp",     .method = HTTP_GET,  .handler = handle_saveminamp },
        { .uri = "/update",         .method = HTTP_POST, .handler = handle_ota_update },
        /* Favicon — suppress browser 404 log noise */
        { .uri = "/favicon.ico",         .method = HTTP_GET, .handler = handle_favicon },
        /* Captive portal detection probes */
        { .uri = "/generate204",         .method = HTTP_GET, .handler = handle_captive_redirect }, /* Android / Chrome (NO underscore) */
        { .uri = "/generate_204",        .method = HTTP_GET, .handler = handle_captive_redirect }, /* older Android */
        { .uri = "/mtuprobe",            .method = HTTP_GET, .handler = handle_captive_redirect }, /* Android MTU probe */
        { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = handle_captive_redirect }, /* iOS / macOS */
        { .uri = "/connecttest.txt",     .method = HTTP_GET, .handler = handle_captive_redirect }, /* Windows */
        { .uri = "/canonical.html",      .method = HTTP_GET, .handler = handle_captive_redirect }, /* Firefox */
        /* Wildcard fallback — catches /time/... and any other unmatched URLs */
        { .uri = "/*",                   .method = HTTP_GET, .handler = handle_wildcard },
    };

    for (int i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(server, &routes[i]);
    }

    ESP_LOGI(TAG, "HTTP server started with %d routes", (int)(sizeof(routes) / sizeof(routes[0])));
    return ESP_OK;
}

