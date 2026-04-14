/*
 * ir_remote.c — Dyson Air Purifier IR remote decoder using ESP-IDF RMT v2
 *
 * Protocol: Pulse Distance Modulation (PDM), 16-bit, 38 kHz carrier
 *   Header:  2250µs mark + 800µs space
 *   Bit:     800µs mark  + 1450µs space (ONE) or 800µs space (ZERO)
 *   Stop:    800µs mark
 *
 * Ported from: Dyson_Air_Purifier_IR_Decoder.ino
 */
#include "ir_remote.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <string.h>

static const char *TAG = "IR_REMOTE";

/* --- Dyson IR protocol timing (microseconds) --- */
#define DYSON_HDR_MARK       2250
#define DYSON_HDR_SPACE      800
#define DYSON_BIT_MARK       800
#define DYSON_ONE_SPACE      1450
#define DYSON_ZERO_SPACE     800
#define TIMING_TOLERANCE     300   /* ±300µs tolerance for matching */

/* --- Dyson button definitions --- */
typedef struct {
    const char *name;
    uint8_t     cmd_id;     /* Middle 8 bits of 16-bit code (normalized) */
    ir_command_t action;    /* Mapped pankha action */
} dyson_button_t;

static const dyson_button_t s_buttons[] = {
    { "POWER",       0x00, IR_CMD_POWER       },
    { "SPEED_UP",    0x05, IR_CMD_SPEED_UP    },
    { "SPEED_DOWN",  0x0F, IR_CMD_SPEED_DOWN  },
    { "OSCILLATION", 0x0A, IR_CMD_OSCILLATION },
    { "TIMER_UP",    0x07, IR_CMD_TIMER_UP    },
    { "TIMER_DOWN",  0x0C, IR_CMD_TIMER_DOWN  },
};
#define NUM_BUTTONS (sizeof(s_buttons) / sizeof(s_buttons[0]))

/* --- Module state --- */
#define MAX_RMT_SYMBOLS 64

typedef struct {
    rmt_symbol_word_t symbols[MAX_RMT_SYMBOLS];
    size_t            num_symbols;
} ir_rx_data_t;

static rmt_channel_handle_t s_rx_channel = NULL;
static QueueHandle_t        s_raw_queue  = NULL;   /* Internal: raw RMT symbols */
static QueueHandle_t        s_cmd_queue  = NULL;   /* External: decoded commands */
static rmt_symbol_word_t    s_rx_buffer[MAX_RMT_SYMBOLS];
static int64_t              s_last_decode_time = 0;
#define DEBOUNCE_US          250000  /* 250ms debounce between commands */

static rmt_receive_config_t s_recv_cfg;

/* --- Timing helper --- */
static bool in_range(uint32_t value, uint32_t target, uint32_t tolerance)
{
    return (value >= (target - tolerance)) && (value <= (target + tolerance));
}

/* --- RMT receive-done callback (ISR context) --- */
static bool IRAM_ATTR ir_rx_done_cb(rmt_channel_handle_t channel,
                                     const rmt_rx_done_event_data_t *edata,
                                     void *user_data)
{
    BaseType_t wake = pdFALSE;
    ir_rx_data_t data;

    size_t n = edata->num_symbols;
    if (n > MAX_RMT_SYMBOLS) n = MAX_RMT_SYMBOLS;
    data.num_symbols = n;
    memcpy(data.symbols, edata->received_symbols, n * sizeof(rmt_symbol_word_t));

    xQueueSendFromISR(s_raw_queue, &data, &wake);
    return wake == pdTRUE;
}

/* --- Decode 16-bit Dyson code from RMT symbols --- */
static ir_command_t decode_dyson(const rmt_symbol_word_t *symbols, size_t count)
{
    if (count < 17) {
        return IR_CMD_NONE;  /* Need header + 16 bits minimum */
    }

    /*
     * TSOP receiver inverts signal:
     *   Mark (IR on)  → output LOW  → level=0
     *   Space (IR off) → output HIGH → level=1
     *
     * Each rmt_symbol_word_t has:
     *   duration0/level0 = first edge,  duration1/level1 = second edge
     *
     * Symbol 0: Header mark (level0=0, ~2250µs) + Header space (level1=1, ~800µs)
     * Symbol 1-16: Bit mark (level0=0, ~800µs) + Bit space (level1=1, 800 or 1450µs)
     */

    /* Validate header */
    if (!in_range(symbols[0].duration0, DYSON_HDR_MARK, TIMING_TOLERANCE) ||
        !in_range(symbols[0].duration1, DYSON_HDR_SPACE, TIMING_TOLERANCE)) {
        return IR_CMD_NONE;
    }

    /* Decode 16 data bits */
    uint32_t code = 0;
    int bits_read = 0;

    for (size_t i = 1; i < count && bits_read < 16; i++) {
        /* Validate bit mark */
        if (!in_range(symbols[i].duration0, DYSON_BIT_MARK, TIMING_TOLERANCE)) {
            break;
        }

        /* Determine bit value from space duration */
        if (in_range(symbols[i].duration1, DYSON_ONE_SPACE, TIMING_TOLERANCE)) {
            code = (code << 1) | 1;
            bits_read++;
        } else if (in_range(symbols[i].duration1, DYSON_ZERO_SPACE, TIMING_TOLERANCE)) {
            code = (code << 1) | 0;
            bits_read++;
        } else if (symbols[i].duration1 == 0 && bits_read == 15) {
            /* Last bit might have no space (stop bit) — treat as zero */
            code = (code << 1) | 0;
            bits_read++;
        } else {
            break;
        }
    }

    if (bits_read != 16) {
        return IR_CMD_NONE;
    }

    /* Validate prefix (first 4 bits) */
    uint8_t prefix = (code >> 12) & 0xF;
    if (prefix != 0x6 && prefix != 0x4) {
        return IR_CMD_NONE;
    }

    /* Extract command ID (middle 8 bits, shifted right by 4 to remove counter) */
    uint8_t found_id = (code >> 4) & 0xFF;

    /* Normalize prefix=0x4 back to 0x6 format */
    if (prefix == 0x4) {
        found_id |= 0x80;
    }

    /* Match against button table */
    for (int i = 0; i < (int)NUM_BUTTONS; i++) {
        uint8_t target_id = (s_buttons[i].cmd_id);

        /* The base address middle byte: e.g. 0x6000→0x00, 0x6054→0x05, etc. */
        /* Original code matched (baseAddr >> 4) & 0xFF */
        /* Our cmd_id is already that value */
        if (found_id == target_id || (found_id ^ 0x28) == target_id) {
            ESP_LOGI(TAG, "IR MATCH: %s (raw=0x%04lX)", s_buttons[i].name, (unsigned long)code);
            return s_buttons[i].action;
        }
    }

    ESP_LOGD(TAG, "IR unmatched: prefix=0x%X id=0x%02X raw=0x%04lX bits=%d",
             prefix, found_id, (unsigned long)code, bits_read);
    return IR_CMD_NONE;
}

/* --- Public API --- */

esp_err_t ir_remote_init(int gpio_num, QueueHandle_t cmd_queue)
{
    s_cmd_queue = cmd_queue;

    /* Create internal raw-data queue */
    s_raw_queue = xQueueCreate(4, sizeof(ir_rx_data_t));
    if (!s_raw_queue) {
        ESP_LOGE(TAG, "Failed to create raw queue");
        return ESP_ERR_NO_MEM;
    }

    /* Configure RMT RX channel */
    rmt_rx_channel_config_t rx_cfg = {
        .gpio_num          = gpio_num,
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = 1000000,   /* 1 MHz = 1µs per tick */
        .mem_block_symbols = 64,
    };

    esp_err_t ret = rmt_new_rx_channel(&rx_cfg, &s_rx_channel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "RMT RX channel create failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Register receive-done callback */
    rmt_rx_event_callbacks_t cbs = {
        .on_recv_done = ir_rx_done_cb,
    };
    ret = rmt_rx_register_event_callbacks(s_rx_channel, &cbs, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "RMT callback register failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Enable channel */
    ret = rmt_enable(s_rx_channel);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "RMT enable failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Configure receive parameters */
    s_recv_cfg.signal_range_min_ns = 1250;       /* Shortest valid pulse ~1.25µs */
    s_recv_cfg.signal_range_max_ns = 12000000;   /* Longest gap ~12ms */

    ESP_LOGI(TAG, "IR remote initialised on GPIO%d", gpio_num);
    return ESP_OK;
}

void ir_receiver_task(void *arg)
{
    ir_rx_data_t rx_data;

    ESP_LOGI(TAG, "IR receiver task started");

    /* Kick off the first receive */
    rmt_receive(s_rx_channel, s_rx_buffer, sizeof(s_rx_buffer), &s_recv_cfg);

    while (1) {
        /* Wait for RMT receive-done event */
        if (xQueueReceive(s_raw_queue, &rx_data, portMAX_DELAY) == pdTRUE) {

            /* Debounce: ignore rapid repeats */
            int64_t now = esp_timer_get_time();
            if ((now - s_last_decode_time) >= DEBOUNCE_US) {

                ir_command_t cmd = decode_dyson(rx_data.symbols, rx_data.num_symbols);
                if (cmd != IR_CMD_NONE) {
                    s_last_decode_time = now;
                    /* Send decoded command to main task */
                    xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(10));
                }
            }

            /* Re-arm the receiver for the next frame */
            rmt_receive(s_rx_channel, s_rx_buffer, sizeof(s_rx_buffer), &s_recv_cfg);
        }
    }
}
