/*
 * buzzer.c — Buzzer feedback driver for TVM Pankha Controller
 */
#include "buzzer.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"

static const char *TAG = "BUZZER";

#define BEEP_ON_MS  200
#define BEEP_OFF_MS 200

static void buzzer_task(void *arg)
{
    pankha_ctx_t *ctx = (pankha_ctx_t *)arg;
    int count = 0;

    while (1) {
        if (xQueueReceive(ctx->buzzer_queue, &count, portMAX_DELAY) == pdTRUE) {
            ESP_LOGD(TAG, "Beeping %d times", count);
            for (int i = 0; i < count; i++) {
                gpio_set_level(GPIO_BUZZER, 1);
                vTaskDelay(pdMS_TO_TICKS(BEEP_ON_MS));
                gpio_set_level(GPIO_BUZZER, 0);
                
                /* Only delay if there's another beep coming */
                if (i < count - 1) {
                    vTaskDelay(pdMS_TO_TICKS(BEEP_OFF_MS));
                }
            }
        }
    }
}

esp_err_t buzzer_init(pankha_ctx_t *ctx)
{
    /* --- GPIO Config --- */
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_BUZZER),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&io_conf);
    if (ret != ESP_OK) return ret;

    gpio_set_level(GPIO_BUZZER, 0);

    /* --- Queue & Task --- */
    ctx->buzzer_queue = xQueueCreate(10, sizeof(int));
    if (!ctx->buzzer_queue) return ESP_ERR_NO_MEM;

    BaseType_t task_ret = xTaskCreate(buzzer_task, "buzzer_task", 2048, ctx, 5, NULL);
    if (task_ret != pdPASS) return ESP_FAIL;

    ESP_LOGI(TAG, "Buzzer initialised on GPIO%d", GPIO_BUZZER);
    return ESP_OK;
}

void buzzer_queue_beep(pankha_ctx_t *ctx, int count)
{
    if (ctx && ctx->buzzer_queue && count > 0) {
        xQueueSend(ctx->buzzer_queue, &count, 0);
    }
}
