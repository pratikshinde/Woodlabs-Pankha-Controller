/*
 * nvs_settings.c — NVS persistent settings load/save
 * All timing values stored in milliseconds (fixes Arduino s↔ms fragility).
 */
#include "nvs_settings.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_log.h"
#include "esp_check.h"

static const char *TAG = "NVS_SET";
static const char *NVS_NAMESPACE = "pankha";

esp_err_t nvs_settings_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition issue, erasing...");
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    return ret;
}

/* --- Helper: read a float from NVS (stored as int32 × 100 for precision) --- */
static float nvs_get_float(nvs_handle_t h, const char *key, float default_val)
{
    int32_t raw;
    if (nvs_get_i32(h, key, &raw) == ESP_OK) {
        return (float)raw / 100.0f;
    }
    return default_val;
}

static void nvs_set_float(nvs_handle_t h, const char *key, float val)
{
    int32_t raw = (int32_t)(val * 100.0f);
    nvs_set_i32(h, key, raw);
}

esp_err_t settings_load(pankha_settings_t *s)
{
    /* Start with defaults */
    pankha_settings_defaults(s);

    nvs_handle_t h;
    esp_err_t ret = nvs_open(NVS_NAMESPACE, NVS_READONLY, &h);
    if (ret == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(TAG, "No saved settings found, using defaults");
        return ESP_OK;
    } else if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS open failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* DAC waveform settings */
    s->min_amp_pct     = nvs_get_float(h, "min_amp",  s->min_amp_pct);
    s->max_amp_pct     = nvs_get_float(h, "max_amp",  s->max_amp_pct);

    uint32_t u32;
    if (nvs_get_u32(h, "pull_ms", &u32)    == ESP_OK) s->pull_time_ms    = u32;
    if (nvs_get_u32(h, "release_ms", &u32) == ESP_OK) s->release_time_ms = u32;

    /* Speed profiles — stored directly in ms */
    if (nvs_get_u32(h, "s1_pull",  &u32) == ESP_OK) s->speeds[0].pull_ms    = u32;
    if (nvs_get_u32(h, "s1_rel",   &u32) == ESP_OK) s->speeds[0].release_ms = u32;
    s->speeds[0].min_amp_pct = nvs_get_float(h, "s1_mamp", s->speeds[0].min_amp_pct);
    s->speeds[0].max_amp_pct = nvs_get_float(h, "s1_amp", s->speeds[0].max_amp_pct);

    if (nvs_get_u32(h, "s2_pull",  &u32) == ESP_OK) s->speeds[1].pull_ms    = u32;
    if (nvs_get_u32(h, "s2_rel",   &u32) == ESP_OK) s->speeds[1].release_ms = u32;
    s->speeds[1].min_amp_pct = nvs_get_float(h, "s2_mamp", s->speeds[1].min_amp_pct);
    s->speeds[1].max_amp_pct = nvs_get_float(h, "s2_amp", s->speeds[1].max_amp_pct);

    if (nvs_get_u32(h, "s3_pull",  &u32) == ESP_OK) s->speeds[2].pull_ms    = u32;
    if (nvs_get_u32(h, "s3_rel",   &u32) == ESP_OK) s->speeds[2].release_ms = u32;
    s->speeds[2].min_amp_pct = nvs_get_float(h, "s3_mamp", s->speeds[2].min_amp_pct);
    s->speeds[2].max_amp_pct = nvs_get_float(h, "s3_amp", s->speeds[2].max_amp_pct);

    /* Test cycles */
    int32_t i32;
    if (nvs_get_i32(h, "num_cyc", &i32) == ESP_OK) s->num_test_cycles = (int)i32;

    nvs_close(h);

    ESP_LOGI(TAG, "Settings loaded: min=%.1f%% max=%.1f%% pull=%lums rel=%lums",
             s->min_amp_pct, s->max_amp_pct,
             (unsigned long)s->pull_time_ms, (unsigned long)s->release_time_ms);
    return ESP_OK;
}

esp_err_t settings_save(const pankha_settings_t *s)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h), TAG, "NVS open failed");

    /* DAC waveform */
    nvs_set_float(h, "min_amp",  s->min_amp_pct);
    nvs_set_float(h, "max_amp",  s->max_amp_pct);
    nvs_set_u32(h, "pull_ms",    s->pull_time_ms);
    nvs_set_u32(h, "release_ms", s->release_time_ms);

    /* Speed profiles */
    nvs_set_u32(h, "s1_pull",  s->speeds[0].pull_ms);
    nvs_set_u32(h, "s1_rel",   s->speeds[0].release_ms);
    nvs_set_float(h, "s1_mamp", s->speeds[0].min_amp_pct);
    nvs_set_float(h, "s1_amp", s->speeds[0].max_amp_pct);

    nvs_set_u32(h, "s2_pull",  s->speeds[1].pull_ms);
    nvs_set_u32(h, "s2_rel",   s->speeds[1].release_ms);
    nvs_set_float(h, "s2_mamp", s->speeds[1].min_amp_pct);
    nvs_set_float(h, "s2_amp", s->speeds[1].max_amp_pct);

    nvs_set_u32(h, "s3_pull",  s->speeds[2].pull_ms);
    nvs_set_u32(h, "s3_rel",   s->speeds[2].release_ms);
    nvs_set_float(h, "s3_mamp", s->speeds[2].min_amp_pct);
    nvs_set_float(h, "s3_amp", s->speeds[2].max_amp_pct);

    /* Test cycles */
    nvs_set_i32(h, "num_cyc", (int32_t)s->num_test_cycles);

    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "All settings saved to NVS");
    return ESP_OK;
}

esp_err_t settings_save_dac(const pankha_settings_t *s)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h), TAG, "NVS open");

    nvs_set_float(h, "min_amp",  s->min_amp_pct);
    nvs_set_float(h, "max_amp",  s->max_amp_pct);
    nvs_set_u32(h, "pull_ms",    s->pull_time_ms);
    nvs_set_u32(h, "release_ms", s->release_time_ms);

    nvs_commit(h);
    nvs_close(h);
    return ESP_OK;
}

esp_err_t settings_save_speeds(const pankha_settings_t *s)
{
    nvs_handle_t h;
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h), TAG, "NVS open");

    for (int i = 0; i < 3; i++) {
        char key_pull[10], key_rel[10], key_amp[10];
        snprintf(key_pull, sizeof(key_pull), "s%d_pull", i + 1);
        snprintf(key_rel,  sizeof(key_rel),  "s%d_rel",  i + 1);
        snprintf(key_amp,  sizeof(key_amp),  "s%d_amp",  i + 1);

        nvs_set_u32(h, key_pull, s->speeds[i].pull_ms);
        nvs_set_u32(h, key_rel,  s->speeds[i].release_ms);
        nvs_set_float(h, key_amp, s->speeds[i].max_amp_pct);

        char key_mamp[10];
        snprintf(key_mamp, sizeof(key_mamp), "s%d_mamp", i + 1);
        nvs_set_float(h, key_mamp, s->speeds[i].min_amp_pct);
    }

    nvs_commit(h);
    nvs_close(h);
    return ESP_OK;
}
