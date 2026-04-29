/*
 * ir_remote.c — Dyson Air Purifier IR remote decoder (Updated for 2026 Remote Model)
 *
 * Protocol: Pulse Distance Modulation (PDM), 16-bit, 38 kHz carrier
 *   Header:  2250µs mark + 800µs space
 *   Bit:     800µs mark  + 1450µs space (ONE) or 800µs space (ZERO)
 *   Stop:    800µs mark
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
#define TIMING_TOLERANCE     400   /* ±400µs tolerance for matching */

/* --- Dyson button definitions (Updated for User's Remote) --- */
typedef struct {
    const char *name;
    uint8_t     cmd_id;     /* Middle 8 bits of 16-bit code */
    ir_command_t action;    /* Mapped pankha action */
} dyson_button_t;

static const dyson_button_t s_buttons[] = {
    { "POWER",       0x00, IR_CMD_POWER       },
    { "SPEED_UP",    0x0A, IR_CMD_SPEED_UP    },
    { "SPEED_DOWN",  0x1F, IR_CMD_SPEED_DOWN  },
    { "OSCILLATION", 0x15, IR_CMD_OSCILLATION },
    { "TIMER_UP",    0x0F, IR_CMD_TIMER_UP    },
    { "TIMER_DOWN",  0x19, IR_CMD_TIMER_DOWN  },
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
#define DEBOUNCE_US          500000  /* 500ms debounce between commands */

static rmt_receive_config_t s_recv_cfg;

/* --- Timing helper --- */
static bool in_range(uint32_t value, uint32_t target, uint32_t tolerance)
{
    uint32_t lo = (target > tolerance) ? (target - tolerance) : 0;
    return (value >= lo) && (value <= (target + tolerance));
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

/* --- Decode Dyson code from RMT symbols --- */
static ir_command_t decode_dyson(const rmt_symbol_word_t *symbols, size_t count)
{
    /* Find header (skip potential noise at start) */
    size_t start_idx = 0;
    while (start_idx < count) {
        if (in_range(symbols[start_idx].duration0, DYSON_HDR_MARK, TIMING_TOLERANCE) &&
            in_range(symbols[start_idx].duration1, DYSON_HDR_SPACE, TIMING_TOLERANCE)) {
            break;
        }
        start_idx++;
    }

    if (start_idx >= count || (count - start_idx) < 17) {
        return IR_CMD_NONE;
    }

    /* Decode up to 16 data bits */
    uint32_t code = 0;
    int bits_read = 0;

    for (size_t i = start_idx + 1; i < count && bits_read < 16; i++) {
        if (!in_range(symbols[i].duration0, DYSON_BIT_MARK, TIMING_TOLERANCE)) {
            break;
        }

        if (in_range(symbols[i].duration1, DYSON_ONE_SPACE, TIMING_TOLERANCE)) {
            code = (code << 1) | 1;
            bits_read++;
        } else if (in_range(symbols[i].duration1, DYSON_ZERO_SPACE, TIMING_TOLERANCE)) {
            code = (code << 1) | 0;
            bits_read++;
        } else if (symbols[i].duration1 == 0) {
            /* Last bit mark captured but space timed out — likely a ZERO at the end */
            if (bits_read >= 15) {
                code = (code << 1) | 0;
                bits_read++;
            }
            break;
        } else {
            break;
        }
    }

    if (bits_read < 15) {
        return IR_CMD_NONE;
    }

    /* Extract ID (middle 8 bits) */
    uint8_t found_id = (code >> 4) & 0xFF;

    /* Match in table */
    for (int i = 0; i < (int)NUM_BUTTONS; i++) {
        if (found_id == s_buttons[i].cmd_id) {
            ESP_LOGI(TAG, "IR MATCH: %s (ID=0x%02X, raw=0x%04lX)", 
                     s_buttons[i].name, found_id, (unsigned long)code);
            return s_buttons[i].action;
        }
    }

    ESP_LOGD(TAG, "IR unmatched: bits=%d ID=0x%02X raw=0x%04lX", 
             bits_read, found_id, (unsigned long)code);
    return IR_CMD_NONE;
}

/* --- Public API --- */

esp_err_t ir_remote_init(int gpio_num, QueueHandle_t cmd_queue)
{
    s_cmd_queue = cmd_queue;

    s_raw_queue = xQueueCreate(4, sizeof(ir_rx_data_t));
    if (!s_raw_queue) return ESP_ERR_NO_MEM;

    rmt_rx_channel_config_t rx_cfg = {
        .gpio_num          = gpio_num,
        .clk_src           = RMT_CLK_SRC_DEFAULT,
        .resolution_hz     = 1000000,
        .mem_block_symbols = 64,
    };

    ESP_ERROR_CHECK(rmt_new_rx_channel(&rx_cfg, &s_rx_channel));

    rmt_rx_event_callbacks_t cbs = { .on_recv_done = ir_rx_done_cb };
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(s_rx_channel, &cbs, NULL));
    ESP_ERROR_CHECK(rmt_enable(s_rx_channel));

    s_recv_cfg.signal_range_min_ns = 1250;
    s_recv_cfg.signal_range_max_ns = 12000000;

    ESP_LOGI(TAG, "IR remote initialised on GPIO%d (Dyson 2026 Profile)", gpio_num);
    return ESP_OK;
}

void ir_receiver_task(void *arg)
{
    ir_rx_data_t rx_data;
    rmt_receive(s_rx_channel, s_rx_buffer, sizeof(s_rx_buffer), &s_recv_cfg);

    while (1) {
        if (xQueueReceive(s_raw_queue, &rx_data, portMAX_DELAY) == pdTRUE) {
            int64_t now = esp_timer_get_time();
            if ((now - s_last_decode_time) >= DEBOUNCE_US) {
                ir_command_t cmd = decode_dyson(rx_data.symbols, rx_data.num_symbols);
                if (cmd != IR_CMD_NONE) {
                    s_last_decode_time = now;
                    xQueueSend(s_cmd_queue, &cmd, pdMS_TO_TICKS(10));
                }
            }
            rmt_receive(s_rx_channel, s_rx_buffer, sizeof(s_rx_buffer), &s_recv_cfg);
        }
    }
}
