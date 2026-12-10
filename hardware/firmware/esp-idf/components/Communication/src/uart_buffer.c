#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <math.h>
#include "sdkconfig.h"
#include "uart_buffer.h"
#include "data.h"
#include "Fault_Indicators_Led.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "board.h"
#include "peripherals.h"
#include "lcd.h"
#include "freertos/queue.h"
#include "esp_timer.h"

#define PIPELINE_START_BIT       BIT0
#define PIPELINE_STOP_BIT        BIT1
#define PIPELINE_RX_STOPPED_BIT  BIT2
#define PIPELINE_UI_STOPPED_BIT  BIT3
#define PIPELINE_PROCESSING_STOPPED_BIT BIT4
#define PIPELINE_STOP_TIMEOUT_MS 1000

#define UART_FRAME_SIZE 17 // 2 bytes header + 1 byte seq + 12 bytes data + 2 bytes CRC
#define UART_UI_REFRESH_MS 50
#define UART_STATS_PERIOD_MS 1000
#define UART_RX_CHUNKS_PER_PASS 16
#define UART_STALE_TIMEOUT_US UART_STREAM_STALE_TIMEOUT_US

typedef enum {
    PIPELINE_UNINITIALIZED,
    PIPELINE_INITIALIZED,
    PIPELINE_STARTING,
    PIPELINE_RUNNING,
    PIPELINE_STOPPING,
} pipeline_state_t;

typedef struct {
    pipeline_state_t state;
    bool uart_owned;
    QueueHandle_t uart_events; // Owned and deleted by the UART driver.
    EventGroupHandle_t lifecycle_events;
    TaskHandle_t rx_task;
    TaskHandle_t ui_task;
    TaskHandle_t processing_task;
    QueueHandle_t lcd_samples; // Queue for passing decoded samples to the LCD task.
    QueueHandle_t processing_samples; // FIFO for the future processing task.
} uart_resources_t;



typedef struct {
    uint8_t bytes[UART_FRAME_SIZE];
    size_t length;
} uart_parser_t;

typedef struct {
    bool baseline_valid;
    uint8_t last_accepted_seq;
    uint64_t generation;
    uint64_t accepted_ordinal;
    int64_t accepted_time_us;
    bool stale;
} sequence_state_t;

typedef struct {
    decoded_sample_t sample;
    uint64_t generation;
    int64_t accepted_time_us;
} lcd_sample_t;


typedef struct {
    uart_parser_t parser;
    sequence_state_t sequence;
    uart_rx_stats_t stats;
    int64_t parser_started_time_us;
} rx_context_t;

static uart_resources_t resources;
static const char *TAG = "UART_Buffer";

static void stream_break_generation(rx_context_t *rx);
static void rx_on_reject(void *context);

static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;
static uart_rx_stats_t rx_stats;
static prediction_result_t prediction_result = {.class_index = -1};
static bool publication_enabled;

static TickType_t ticks_at_least_one(uint32_t milliseconds) {
    TickType_t ticks = pdMS_TO_TICKS(milliseconds);
    return ticks > 0 ? ticks : 1;
}

static void stats_publish(const uart_rx_stats_t *stats) {
    portENTER_CRITICAL(&stats_lock);
    // The UI owns this counter; RX publication must preserve it.
    uint64_t display_updates = rx_stats.display_updates;
    uint64_t consumed_samples = rx_stats.consumed_samples;
    uint64_t obsolete_samples = rx_stats.obsolete_samples;
    rx_stats = *stats;
    rx_stats.display_updates = display_updates;
    rx_stats.consumed_samples = consumed_samples;
    rx_stats.obsolete_samples = obsolete_samples;
    portEXIT_CRITICAL(&stats_lock);
}

esp_err_t uart_get_rx_stats(uart_rx_stats_t *out) {
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&stats_lock);
    *out = rx_stats;
    portEXIT_CRITICAL(&stats_lock);

    return ESP_OK;
}

void prediction_get_result(prediction_result_t *out) {
    if (out == NULL) return;
    portENTER_CRITICAL(&stats_lock);
    *out = prediction_result;
    portEXIT_CRITICAL(&stats_lock);
}

bool prediction_publish_result(const prediction_result_t *result) {
    if (result == NULL || processing_task_should_stop()) return false;
    uart_rx_stats_t health;
    int64_t now_us = esp_timer_get_time();
    if (uart_get_rx_stats(&health) != ESP_OK ||
        !prediction_result_current(result, &health, now_us)) {
        return false;
    }
    portENTER_CRITICAL(&stats_lock);
    /* Recheck the generation while copying. UI independently checks ages. */
    bool current = publication_enabled &&
                   result->generation == rx_stats.stream_generation &&
                   !rx_stats.stream_stale;
    if (current) {
        uint64_t version = prediction_result.version + 1;
        prediction_result = *result;
        prediction_result.version = version;
    }
    portEXIT_CRITICAL(&stats_lock);
    return current;
}

static void prediction_clear(prediction_reason_t reason) {
    portENTER_CRITICAL(&stats_lock);
    if (reason == PREDICTION_REASON_STOP) publication_enabled = false;
    uint64_t version = prediction_result.version + 1;
    prediction_result = (prediction_result_t){
        .state = PREDICTION_UNAVAILABLE, .reason = reason,
        .class_index = -1, .version = version,
    };
    portEXIT_CRITICAL(&stats_lock);
}

void prediction_invalidate(uint64_t generation, prediction_reason_t reason) {
    portENTER_CRITICAL(&stats_lock);
    if (publication_enabled && generation == rx_stats.stream_generation) {
        uint64_t version = prediction_result.version + 1;
        prediction_result = (prediction_result_t){
            .state = PREDICTION_UNAVAILABLE, .reason = reason,
            .generation = generation, .class_index = -1, .version = version,
        };
    }
    portEXIT_CRITICAL(&stats_lock);
}



static bool valid_port(uart_port_t port) {
    return port >= UART_NUM_0 && port < UART_NUM_MAX;
}

static TickType_t stop_timeout_ticks(void) {
    TickType_t ticks = pdMS_TO_TICKS(PIPELINE_STOP_TIMEOUT_MS);
    return ticks > 0 ? ticks : 1;
}

esp_err_t pipeline_init(void) {
    if (resources.state != PIPELINE_UNINITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }

    resources.lifecycle_events = xEventGroupCreate();
    if (resources.lifecycle_events == NULL) {
        return ESP_ERR_NO_MEM;
    }
    resources.lcd_samples = xQueueCreate(1, sizeof(lcd_sample_t));
    if (resources.lcd_samples == NULL) {
        vEventGroupDelete(resources.lifecycle_events);
        resources.lifecycle_events = NULL;
        return ESP_ERR_NO_MEM;
    }
    resources.processing_samples = xQueueCreate(
        UART_PROCESSING_QUEUE_LENGTH,
        sizeof(sample_message_t));
    if (resources.processing_samples == NULL) {
        vQueueDelete(resources.lcd_samples);
        resources.lcd_samples = NULL;
        vEventGroupDelete(resources.lifecycle_events);
        resources.lifecycle_events = NULL;
        return ESP_ERR_NO_MEM;
    }
    // Reset counters to zero at successful initialization
    portENTER_CRITICAL(&stats_lock);
    rx_stats = (uart_rx_stats_t){0};
    publication_enabled = false;
    portEXIT_CRITICAL(&stats_lock);

    prediction_clear(PREDICTION_REASON_INPUT);
    resources.state = PIPELINE_INITIALIZED;
    return ESP_OK;
}

esp_err_t RX_RING_BUFFER_Init(void) {
    if ((resources.state != PIPELINE_INITIALIZED &&
         resources.state != PIPELINE_STARTING) || resources.uart_owned) {
        return ESP_ERR_INVALID_STATE;
    }

    // Reject unconfirmed wiring instead of silently retaining a pin mapping.
    if (!valid_port(UART_PORT_NUM) || !GPIO_IS_VALID_OUTPUT_GPIO(UART_TX_PIN) ||
        !GPIO_IS_VALID_GPIO(UART_RX_PIN) || UART_TX_PIN == UART_RX_PIN ||
        UART_BAUD_RATE <= 0 || RX_BUF_SIZE <= 0 || UART_RX_EVENT_QUEUE_SIZE <= 0) {
        return ESP_ERR_INVALID_ARG;
    }

#if defined(CONFIG_ESP_CONSOLE_UART) && CONFIG_ESP_CONSOLE_UART
    if (CONFIG_ESP_CONSOLE_UART_NUM == UART_PORT_NUM) {
        ESP_LOGE(TAG, "Console and sample link cannot share the same UART");
        return ESP_ERR_INVALID_STATE;
    }
#endif

    if (uart_is_driver_installed(UART_PORT_NUM)) {
        return ESP_ERR_INVALID_STATE;
    }

    const uart_config_t uart_cfg = {
        .baud_rate  = UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t err = uart_param_config(UART_PORT_NUM, &uart_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART parameters: %s", esp_err_to_name(err));
        return err;
    }
    err = uart_set_pin(UART_PORT_NUM, UART_TX_PIN, UART_RX_PIN,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART pins: %s", esp_err_to_name(err));
        return err;
    }

    // The driver owns its RX ring and event queue; application code only borrows the handle.
    err = uart_driver_install(UART_PORT_NUM, RX_BUF_SIZE, 0,
                              UART_RX_EVENT_QUEUE_SIZE, &resources.uart_events, 0);
    if (err != ESP_OK) {
        resources.uart_events = NULL;
        ESP_LOGE(TAG, "Failed to install UART driver: %s", esp_err_to_name(err));
        return err;
    }
    resources.uart_owned = true;

    // Set data thresholds without replacing the driver's default error interrupt mask.
    err = uart_set_rx_full_threshold(UART_PORT_NUM, UART_RX_FIFO_FULL_THRESHOLD);
    if (err == ESP_OK) {
        err = uart_set_rx_timeout(UART_PORT_NUM, UART_RX_TIMEOUT_SYMBOLS);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure UART thresholds: %s", esp_err_to_name(err));
        esp_err_t cleanup_err = uart_driver_delete(UART_PORT_NUM);
        if (cleanup_err == ESP_OK) {
            resources.uart_owned = false;
            resources.uart_events = NULL;
        } else {
            // A retained, partially configured driver must never be started as usable.
            resources.state = PIPELINE_STOPPING;
            ESP_LOGE(TAG, "UART rollback failed: %s", esp_err_to_name(cleanup_err));
        }
    }
    return err;
}

esp_err_t pipeline_stop(void) {
    if (resources.state == PIPELINE_UNINITIALIZED) {
        return ESP_OK;
    }

    // Lifecycle functions are control-task only; a worker cannot wait for its own stop.
    TaskHandle_t caller = xTaskGetCurrentTaskHandle();
    if ((resources.rx_task != NULL && caller == resources.rx_task) ||
        (resources.ui_task != NULL && caller == resources.ui_task) ||
        (resources.processing_task != NULL && caller == resources.processing_task)) {
        return ESP_ERR_INVALID_STATE;
    }

    resources.state = PIPELINE_STOPPING;
    prediction_clear(PREDICTION_REASON_STOP);
    EventBits_t required = 0;
    if (resources.rx_task != NULL) required |= PIPELINE_RX_STOPPED_BIT;
    if (resources.ui_task != NULL) required |= PIPELINE_UI_STOPPED_BIT;
    if (resources.processing_task != NULL) required |= PIPELINE_PROCESSING_STOPPED_BIT;
    xEventGroupSetBits(resources.lifecycle_events, PIPELINE_STOP_BIT);

    if (required != 0) {
        EventBits_t stopped = xEventGroupWaitBits(resources.lifecycle_events, required,
                                                  pdFALSE, pdTRUE, stop_timeout_ticks());
        if ((stopped & required) != required) {
            ESP_LOGE(TAG, "Pipeline stop timed out; resources retained for a later retry");
            return ESP_ERR_TIMEOUT;
        }
    }

    prediction_clear(PREDICTION_REASON_STOP);

    // An acknowledgment can wake this core before the worker finishes SetBits.
    // Wait until both workers actually park before deleting their event group.
    TickType_t remaining = stop_timeout_ticks();
    while ((resources.rx_task != NULL && eTaskGetState(resources.rx_task) != eSuspended) ||
           (resources.ui_task != NULL && eTaskGetState(resources.ui_task) != eSuspended) ||
           (resources.processing_task != NULL &&
            eTaskGetState(resources.processing_task) != eSuspended)) {
        if (remaining == 0) {
            ESP_LOGE(TAG, "Pipeline workers did not park; resources retained for a later retry");
            return ESP_ERR_TIMEOUT;
        }
        --remaining;
        vTaskDelay(1);
    }

    // Workers are suspended after acknowledgment; no kernel resource access remains.
    if (resources.rx_task != NULL) {
        vTaskDelete(resources.rx_task);
        resources.rx_task = NULL;
    }
    if (resources.ui_task != NULL) {
        vTaskDelete(resources.ui_task);
        resources.ui_task = NULL;
    }
    if (resources.processing_task != NULL) {
        vTaskDelete(resources.processing_task);
        resources.processing_task = NULL;
    }
    if (resources.uart_owned) {
        esp_err_t err = uart_driver_delete(UART_PORT_NUM);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to remove owned UART driver: %s", esp_err_to_name(err));
            return err;
        }
        resources.uart_owned = false;
        resources.uart_events = NULL;
    }

    // delete the queue for passing samples to lcd task
    vQueueDelete(resources.lcd_samples);
    resources.lcd_samples = NULL;
    vQueueDelete(resources.processing_samples);
    resources.processing_samples = NULL;

    // delete the event group
    vEventGroupDelete(resources.lifecycle_events);
    resources.lifecycle_events = NULL;
    resources.state = PIPELINE_UNINITIALIZED;
    return ESP_OK;
}

esp_err_t pipeline_start(void) {
    if (resources.state != PIPELINE_INITIALIZED) {
        return ESP_ERR_INVALID_STATE;
    }
    resources.state = PIPELINE_STARTING;

    esp_err_t err = ESP_ERR_NO_MEM;
    if (xTaskCreate(lcd_prediction_task, "lcd_prediction", UART_UI_TASK_STACK_SIZE,
                     NULL, UART_UI_TASK_PRIORITY, &resources.ui_task) != pdPASS) {
        goto fail;
    }
    if (xTaskCreate(processing_task, "processing", UART_PROCESSING_TASK_STACK_SIZE,
                     NULL, UART_PROCESSING_TASK_PRIORITY,
                     &resources.processing_task) != pdPASS) {
        goto fail;
    }
    if (xTaskCreate(uart_Ring_Buffer_task, "uart_rx_task", UART_RX_TASK_STACK_SIZE,
                     NULL, UART_RX_TASK_PRIORITY, &resources.rx_task) != pdPASS) {
        goto fail;
    }

    if (!resources.uart_owned) {
        err = RX_RING_BUFFER_Init();
        if (err != ESP_OK) goto fail;
    }
    err = uart_flush_input(UART_PORT_NUM);
    if (err != ESP_OK) goto fail;

    resources.state = PIPELINE_RUNNING;
    portENTER_CRITICAL(&stats_lock);
    publication_enabled = true;
    portEXIT_CRITICAL(&stats_lock);
    xEventGroupSetBits(resources.lifecycle_events, PIPELINE_START_BIT);
    ESP_LOGI(TAG,
             "Pipeline started: UART%d %d baud; FIFO=%d, processing enabled",
             (int)UART_PORT_NUM,
             UART_BAUD_RATE,
             UART_PROCESSING_QUEUE_LENGTH);
    return ESP_OK;

fail:
    ESP_LOGE(TAG, "Pipeline startup failed: %s", esp_err_to_name(err));
    esp_err_t cleanup_err = pipeline_stop();
    return cleanup_err == ESP_OK ? err : cleanup_err;
}

static bool task_wait_for_start(void) {
    EventBits_t bits = xEventGroupWaitBits(resources.lifecycle_events,
                                           PIPELINE_START_BIT | PIPELINE_STOP_BIT,
                                           pdFALSE, pdFALSE, portMAX_DELAY);
    return (bits & PIPELINE_STOP_BIT) == 0;
}

static void task_park(EventBits_t stopped_bit) {
    xEventGroupSetBits(resources.lifecycle_events, stopped_bit);
    // The control task deletes this worker after acknowledgment, before releasing resources.
    vTaskSuspend(NULL);
}

bool processing_task_wait_for_start(void) {
    return task_wait_for_start();
}

bool processing_task_should_stop(void) {
    return (xEventGroupGetBits(resources.lifecycle_events) &
            PIPELINE_STOP_BIT) != 0;
}

void processing_task_park(void) {
    task_park(PIPELINE_PROCESSING_STOPPED_BIT);
}

bool processing_receive_sample(sample_message_t *message, TickType_t wait) {
    if (message == NULL || resources.processing_samples == NULL) {
        return false;
    }

    if (xQueueReceive(resources.processing_samples, message, wait) != pdTRUE) {
        return false;
    }

    portENTER_CRITICAL(&stats_lock);
    ++rx_stats.consumed_samples;
    portEXIT_CRITICAL(&stats_lock);
    return true;
}

void processing_record_obsolete(void) {
    portENTER_CRITICAL(&stats_lock);
    ++rx_stats.obsolete_samples;
    portEXIT_CRITICAL(&stats_lock);
}

static uint16_t crc16_ibm3740(const uint8_t *data, size_t length) {
    uint16_t crc = 0xFFFF;

    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)data[i] << 8;

        for (int bit = 0; bit < 8; ++bit) {
            if ((crc & 0x8000u) != 0) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }

    return crc;
}

static int16_t decode_i16_le(const uint8_t *bytes) {
    uint16_t raw = (uint16_t)bytes[0] |
                   ((uint16_t)bytes[1] << 8);

    int32_t signed_value = (raw >= 0x8000u)
                         ? (int32_t)raw - 65536
                         : (int32_t)raw;

    return (int16_t)signed_value;
}

static void parser_reset(uart_parser_t *parser) {
    if (parser != NULL) {
        /*
         * Previous bytes do not need clearing. Only bytes below length
         * are considered valid.
         */
        parser->length = 0;
    }
}

static bool parse_uart_data(const uint8_t *data,
                            size_t length,
                            decoded_sample_t *sample) {
    if (data == NULL || sample == NULL || length != UART_FRAME_SIZE) {
        return false;
    }

    if (data[0] != 0xA5 || data[1] != 0x5A) {
        return false;
    }

    uint16_t calculated_crc = crc16_ibm3740(data, 15);

    /* CRC low byte first on the wire. */
    uint16_t received_crc = (uint16_t)data[15] |
                            ((uint16_t)data[16] << 8);

    if (calculated_crc != received_crc) {
        return false;
    }

    decoded_sample_t decoded = {
        .seq = data[2],
        .va = decode_i16_le(&data[3]),
        .vb = decode_i16_le(&data[5]),
        .vc = decode_i16_le(&data[7]),
        .ia = decode_i16_le(&data[9]),
        .ib = decode_i16_le(&data[11]),
        .ic = decode_i16_le(&data[13]),
    };

    *sample = decoded;
    return true;
}

static void parser_discard_first(uart_parser_t *parser,
                                  uart_rx_stats_t *stats) {
    if (parser->length == 0) {
        return;
    }

    --parser->length;

    if (parser->length > 0) {
        memmove(parser->bytes,
                parser->bytes + 1,
                parser->length);
    }

    ++stats->resync_bytes;
}

typedef void (*sample_callback_t)(const decoded_sample_t *sample,
                                  void *context);
typedef void (*reject_callback_t)(void *context);

static void parser_feed(uart_parser_t *parser,
                         const uint8_t *data,
                         size_t length,
                         sample_callback_t on_sample,
                         reject_callback_t on_reject,
                         void *context,
                         uart_rx_stats_t *stats) {
    if (parser == NULL || data == NULL || stats == NULL) {
        return;
    }

    for (size_t i = 0; i < length; ++i) {
        /*
         * Normal operation always leaves length below UART_FRAME_SIZE
         * before appending. Guard against invalid caller state.
         */
        if (parser->length >= UART_FRAME_SIZE) {
            parser_reset(parser);
            ++stats->api_errors;
        }

        parser->bytes[parser->length++] = data[i];

        while (parser->length > 0) {
            if (parser->bytes[0] != 0xA5) {
                parser_discard_first(parser, stats);
                continue;
            }

            if (parser->length < 2) {
                break;  // Preserve a partial A5 header.
            }

            if (parser->bytes[1] != 0x5A) {
                parser_discard_first(parser, stats);
                continue;
            }

            if (parser->length < UART_FRAME_SIZE) {
                break;  // Preserve the partial frame across reads.
            }

            decoded_sample_t sample;

            if (parse_uart_data(parser->bytes,
                                UART_FRAME_SIZE,
                                &sample)) {
                ++stats->valid_frames;
                parser_reset(parser);

                if (on_sample != NULL) {
                    on_sample(&sample, context);
                }

                break;
            }

            /*
             * Header is correct and the candidate has 17 bytes,
             * so rejection here is a CRC failure.
             *
             * Discard one byte and immediately rescan the suffix.
             */
            ++stats->crc_failures;
            if (on_reject != NULL) {
                on_reject(context);
            }
            parser_discard_first(parser, stats);
        }
    }
}

static void sample_to_lcd(const decoded_sample_t *sample, void *context) {
    rx_context_t *rx = context;
    lcd_sample_t mailbox_sample = {
        .sample = *sample,
        .generation = rx->sequence.generation,
        .accepted_time_us = rx->sequence.accepted_time_us,
    };

    /*
     * Latest-sample diagnostic mailbox only.
     * This is not the ordered processing queue required in S3.
     */
    if (xQueueOverwrite(resources.lcd_samples, &mailbox_sample) != pdPASS) {
        ++rx->stats.mailbox_errors;
    }
}

static void stream_break_generation(rx_context_t *rx) {
    rx->sequence.generation++;
    rx->stats.stream_generation = rx->sequence.generation;
    rx->stats.stream_stale = false;
    stats_publish(&rx->stats);
}

static void rx_on_reject(void *context) {
    rx_context_t *rx = context;
    stream_break_generation(rx);
}

static bool submit_processing_sample(rx_context_t *rx,
                                     const decoded_sample_t *sample) {
    sample_message_t message = {
        .sample = *sample,
        .generation = rx->sequence.generation,
        .accepted_ordinal = rx->sequence.accepted_ordinal,
        .accepted_time_us = rx->sequence.accepted_time_us,
    };

    if (xQueueSend(resources.processing_samples, &message, 0) != pdTRUE) {
        ++rx->stats.queue_drops;
        /* The accepted frame was not delivered; subsequent messages start a new generation. */
        stream_break_generation(rx);
        stats_publish(&rx->stats);
        return false;
    }

    ++rx->stats.queued_samples;
    UBaseType_t queued = uxQueueMessagesWaiting(resources.processing_samples);
    if ((uint32_t)queued > rx->stats.queue_high_water) {
        rx->stats.queue_high_water = (uint32_t)queued;
    }
    return true;
}

static void rx_on_frame(const decoded_sample_t *sample, void *context) {
    rx_context_t *rx = context;
    uart_rx_stats_t *stats = &rx->stats;
    sequence_state_t *sequence = &rx->sequence;

    if (sequence->baseline_valid) {
        if (sample->seq == sequence->last_accepted_seq) {
            ++stats->duplicate_frames;
            return;  // Do not send duplicates to the LCD.
        }

        if (sample->seq != (uint8_t)(sequence->last_accepted_seq + 1u)) {
            ++stats->sequence_discontinuities;
            stream_break_generation(rx);
        }
    } else if (sequence->generation == 0) {
        sequence->generation = 1;
    }

    sequence->baseline_valid = true;
    sequence->last_accepted_seq = sample->seq;
    sequence->accepted_ordinal++;
    sequence->accepted_time_us = esp_timer_get_time();
    sequence->stale = false;
    stats->last_accepted_time_us = sequence->accepted_time_us;
    stats->stream_generation = sequence->generation;
    stats->stream_stale = false;



    ++stats->accepted_frames;

    /* Publish health before handing the message to a concurrent consumer. */
    stats_publish(stats);
    (void)submit_processing_sample(rx, sample);
    sample_to_lcd(sample, rx);
}

static void sequence_reset(sequence_state_t *sequence) {
    sequence->baseline_valid = false;
    sequence->last_accepted_seq = 0;
    sequence->generation++;
}

static void stream_mark_stale(rx_context_t *rx) {
    if (!rx->sequence.stale) {
        sequence_reset(&rx->sequence);
        rx->sequence.stale = true;
        rx->stats.stream_generation = rx->sequence.generation;
        rx->stats.stream_stale = true;
        ++rx->stats.stale_transitions;
    }

    rx->parser_started_time_us = 0;
    parser_reset(&rx->parser);

    if (uart_flush_input(UART_PORT_NUM) != ESP_OK) {
        ++rx->stats.api_errors;
    }
    stats_publish(&rx->stats);
}

static bool stream_expired(const rx_context_t *rx, int64_t now_us) {
    if (!rx->sequence.stale &&
        rx->sequence.accepted_time_us != 0 &&
        now_us >= rx->sequence.accepted_time_us &&
        now_us - rx->sequence.accepted_time_us >= UART_STALE_TIMEOUT_US) {
        return true;
    }

    return rx->parser.length > 0 &&
           rx->parser_started_time_us != 0 &&
           now_us >= rx->parser_started_time_us &&
           now_us - rx->parser_started_time_us >= UART_STALE_TIMEOUT_US;
}

static bool event_requires_discard(const uart_event_t *event,
                                   uart_rx_stats_t *stats) {
    switch (event->type) {
        case UART_FIFO_OVF:
        case UART_BUFFER_FULL:
        case UART_FRAME_ERR:
        case UART_PARITY_ERR:
        case UART_BREAK:
            ++stats->uart_errors;
            return true;

        default:
            return false;
    }
}

static bool service_pending_events(uart_rx_stats_t *stats) {
    uart_event_t event;
    bool discard = false;

    /*
     * Bounded event draining. Old UART_DATA size fields are not used
     * as promises that those bytes are still present.
     */
    for (unsigned i = 0; i < UART_RX_EVENT_QUEUE_SIZE; ++i) {
        if (xQueueReceive(resources.uart_events, &event, 0) != pdTRUE) {
            break;
        }

        if (event_requires_discard(&event, stats)) {
            discard = true;
        }
    }

    return discard;
}

static void discard_uart_input(rx_context_t *rx) {
    parser_reset(&rx->parser);
    rx->parser_started_time_us = 0;
    stream_mark_stale(rx);
    ++rx->stats.input_discards;
}

void uart_Ring_Buffer_task(void *pvParameters) {
    (void)pvParameters;

    uint8_t rx_chunk[64];
    rx_context_t rx = {0};

    TickType_t event_timeout = ticks_at_least_one(10);


    if (task_wait_for_start()) {
        while ((xEventGroupGetBits(resources.lifecycle_events) &
                PIPELINE_STOP_BIT) == 0) {

            size_t available = 0;

            if (uart_get_buffered_data_len(UART_PORT_NUM,
                                           &available) != ESP_OK) {
                ++rx.stats.api_errors;
                stats_publish(&rx.stats);
                vTaskDelay(1);
                continue;
            }

            if (available > rx.stats.rx_high_water) {
                rx.stats.rx_high_water = (uint32_t)available;
            }

            /*
             * Do not wait for another event when bytes are already
             * buffered. Otherwise block until data or timeout.
             */
            uart_event_t event;
            bool discard = false;
            TickType_t wait = available > 0 ? 0 : event_timeout;

            if (xQueueReceive(resources.uart_events,
                              &event,
                              wait) == pdTRUE) {
                discard = event_requires_discard(&event, &rx.stats);
            }

            if (stream_expired(&rx, esp_timer_get_time())) {
                stream_mark_stale(&rx);
                stats_publish(&rx.stats);
                continue;
            }

            if (service_pending_events(&rx.stats)) {
                discard = true;
            }

            if (discard) {
                discard_uart_input(&rx);
                stats_publish(&rx.stats);
                continue;
            }

            /*
             * Drain bounded chunks, checking stop/error events between
             * chunks. The next outer pass continues any remaining data.
             */
            for (unsigned chunk = 0;
                 chunk < UART_RX_CHUNKS_PER_PASS;
                 ++chunk) {

                if ((xEventGroupGetBits(resources.lifecycle_events) &
                     PIPELINE_STOP_BIT) != 0) {
                    break;
                }

                if (service_pending_events(&rx.stats)) {
                    discard_uart_input(&rx);
                    break;
                }

                if (stream_expired(&rx, esp_timer_get_time())) {
                    stream_mark_stale(&rx);
                    break;
                }

                if (uart_get_buffered_data_len(UART_PORT_NUM,
                                               &available) != ESP_OK) {
                    ++rx.stats.api_errors;
                    break;
                }

                if (available > rx.stats.rx_high_water) {
                    rx.stats.rx_high_water = (uint32_t)available;
                }

                if (available == 0) {
                    break;
                }

                size_t requested = available < sizeof(rx_chunk)
                                 ? available
                                 : sizeof(rx_chunk);

                int len = uart_read_bytes(UART_PORT_NUM,
                                           rx_chunk,
                                           requested,
                                           0);

                if (len < 0) {
                    ++rx.stats.api_errors;
                    break;
                }

                if (len == 0) {
                    break;
                }

                rx.stats.rx_bytes += (uint64_t)len;

                if (rx.parser.length == 0) {
                    rx.parser_started_time_us = esp_timer_get_time();
                }

                /*
                 * If an error became visible during the read, discard
                 * this local chunk as well as uncertain driver input.
                 */
                if (service_pending_events(&rx.stats)) {
                    discard_uart_input(&rx);
                    break;
                }

                parser_feed(&rx.parser,
                            rx_chunk,
                            (size_t)len,
                            rx_on_frame,
                            rx_on_reject,
                            &rx,
                            &rx.stats);

                if (rx.parser.length == 0) {
                    rx.parser_started_time_us = 0;
                }
            }

            stats_publish(&rx.stats);
        }
    }

    task_park(PIPELINE_RX_STOPPED_BIT);
}


static void lcd_print_row(uint8_t address, const char *text) {
    char row[17];
    size_t length = strlen(text);

    if (length > 16) {
        length = 16;
    }

    memset(row, ' ', 16);
    memcpy(row, text, length);
    row[16] = '\0';

    lcd_send_command(address);
    lcd_print(row);
}

// Locked increment of the display_updates counter to avoid race conditions
static void stats_increment_display_updates(void) {
    portENTER_CRITICAL(&stats_lock);
    ++rx_stats.display_updates;
    portEXIT_CRITICAL(&stats_lock);
}

static bool stats_sample_fresh(const uart_rx_stats_t *stats, int64_t now_us) {
    return stats != NULL &&
           !stats->stream_stale &&
           stats->last_accepted_time_us != 0 &&
           now_us >= stats->last_accepted_time_us &&
           now_us - stats->last_accepted_time_us < UART_STALE_TIMEOUT_US;
}


void lcd_prediction_task(void *pvParameters) {
    (void)pvParameters;

    if (task_wait_for_start()) {
        TickType_t refresh = ticks_at_least_one(UART_UI_REFRESH_MS);
        TickType_t log_period = ticks_at_least_one(UART_STATS_PERIOD_MS);
        TickType_t last_log = xTaskGetTickCount();

        
        char displayed[2][17] = {{0}};

        int64_t last_good_us = 0;                 // NEW: time of last valid prediction 
        const int64_t LCD_HOLD_US = 300000;       // NEW: keep last screen up to 300 ms
        
        while ((xEventGroupGetBits(resources.lifecycle_events) &
                PIPELINE_STOP_BIT) == 0) {

            EventBits_t bits = xEventGroupWaitBits(
                resources.lifecycle_events,
                PIPELINE_STOP_BIT,
                pdFALSE,
                pdTRUE,
                refresh
            );

            if ((bits & PIPELINE_STOP_BIT) != 0) {
                break;
            }

            uart_rx_stats_t stats;
            if (uart_get_rx_stats(&stats) != ESP_OK) {
                continue;
            }

            prediction_result_t result;
            prediction_get_result(&result);
            TickType_t now = xTaskGetTickCount();
            int64_t now_us = esp_timer_get_time();
            bool hold = false;
            bool sample_fresh = stats_sample_fresh(&stats, now_us);
            //prediction_result_t result;
            //prediction_get_result(&result);
            
            if (!sample_fresh ||
                !prediction_result_current(&result, &stats, now_us)) {
                LED_fault_control(0);                 // all off
            } else {
                switch (result.state) {
                    case PREDICTION_NON_ANOMALOUS:
                        LED_fault_control(11);             // Healthy
                        break;

                    case PREDICTION_CLASSIFIED:
                        LED_fault_control(result.class_index + 1);
                        break;

                    default:
                        LED_fault_control(0);             // warmup/error/unavailable
                    break;
                }
            }


            char rows[2][17] = {"DATA UNAVAILABLE", "WAITING FOR RX"};
            if (!sample_fresh) {
                if (stats.last_accepted_time_us != 0) {
                    snprintf(rows[1], sizeof(rows[1]), "STALE UART DATA");
                }
            } else if (prediction_result_current(&result, &stats, now_us)) {
                last_good_us = now_us;
                switch (result.state) {
                    case PREDICTION_WARMUP:
                        snprintf(rows[0], sizeof(rows[0]), "WARMING UP");
                        snprintf(rows[1], sizeof(rows[1]), "COLLECTING DATA");
                        break;
                    case PREDICTION_NON_ANOMALOUS:
                        snprintf(rows[0], sizeof(rows[0]), "NO ANOMALY");
                        snprintf(rows[1], sizeof(rows[1]), "D:%.3f", result.distance);
                        break;
                    case PREDICTION_CLASSIFYING:
                        snprintf(rows[0], sizeof(rows[0]), "CLASSIFYING");
                        snprintf(rows[1], sizeof(rows[1]), "ANOMALY DETECTED");
                        break;
                    case PREDICTION_CLASSIFIED:
                        snprintf(rows[0], sizeof(rows[0]), "CLASS: %s", model_class_name(result.class_index));
                        snprintf(rows[1], sizeof(rows[1]), "D:%.3f", result.distance);
                        break;
                    default:
                        snprintf(rows[1], sizeof(rows[1]), "MODEL ERROR");
                        break;
                }
            } else if (last_good_us != 0 && now_us - last_good_us < LCD_HOLD_US) {
                hold = true;                              /* NEW: brief gap, keep old screen */
            } else {
                snprintf(rows[1], sizeof(rows[1]), "WAITING RESULT");
            }

            if (!hold && (strcmp(displayed[0], rows[0]) != 0 || strcmp(displayed[1], rows[1]) != 0) &&
                lcd_begin_update()) {
                prediction_result_t latest;
                prediction_get_result(&latest);
                if (latest.version != result.version) continue;
                for (unsigned row = 0; row < 2; ++row) {
                    if (strcmp(displayed[row], rows[row]) != 0) {
                        lcd_print_row(row == 0 ? 0x80 : 0xC0, rows[row]);
                        if (lcd_get_status() != ESP_OK) {
                            memset(displayed, 0, sizeof(displayed));
                            break;
                        }
                        snprintf(displayed[row], sizeof(displayed[row]), "%s", rows[row]);
                        stats_increment_display_updates();
                    }
                }
            }

            if ((TickType_t)(now - last_log) >= log_period) {
                last_log = now;
                if (uart_get_rx_stats(&stats) != ESP_OK) {
                    continue;
                }

                int64_t log_now_us = esp_timer_get_time();
                bool log_sample_fresh = stats_sample_fresh(&stats, log_now_us);
                int64_t sample_age_us = stats.last_accepted_time_us != 0 &&
                                        log_now_us >= stats.last_accepted_time_us
                                      ? log_now_us - stats.last_accepted_time_us
                                      : -1;

                ESP_LOGI(TAG,
                          "UART bytes=%" PRIu64
                          " valid=%" PRIu64
                          " accepted=%" PRIu64
                          " duplicates=%" PRIu64
                          " seq_gaps=%" PRIu64
                          " display_updates=%" PRIu64
                         " crc_bad=%" PRIu64
                         " resync_bytes=%" PRIu64
                         " uart_err=%" PRIu64
                          " discards=%" PRIu64
                          " api_err=%" PRIu64
                           " mailbox_err=%" PRIu64
                           " queued=%" PRIu64
                           " queue_drop=%" PRIu64
                           " consumed=%" PRIu64
                           " obsolete=%" PRIu64
                           " queue_peak=%" PRIu32
                           " rx_peak=%" PRIu32
                           " fresh=%d age_us=%" PRId64
                           " generation=%" PRIu64
                           " stale=%" PRIu64,
                         stats.rx_bytes,
                          stats.valid_frames,
                          stats.accepted_frames,
                          stats.duplicate_frames,
                          stats.sequence_discontinuities,
                          stats.display_updates,
                         stats.crc_failures,
                         stats.resync_bytes,
                         stats.uart_errors,
                         stats.input_discards,
                           stats.api_errors,
                           stats.mailbox_errors,
                           stats.queued_samples,
                           stats.queue_drops,
                           stats.consumed_samples,
                           stats.obsolete_samples,
                           stats.queue_high_water,
                           stats.rx_high_water,
                           log_sample_fresh,
                           sample_age_us,
                           stats.stream_generation,
                           stats.stale_transitions);

                processing_snapshot_t processing;
                processing_get_snapshot(&processing);
                prediction_get_result(&result);
                if (uart_get_rx_stats(&stats) != ESP_OK) continue;
                int64_t result_now_us = esp_timer_get_time();
                bool result_current = prediction_result_current(&result, &stats, result_now_us);
                const char *class_name = result_current && result.state == PREDICTION_CLASSIFIED
                                       ? model_class_name(result.class_index) : "-";
                int64_t result_age_us = result.window_end_time_us > 0 && result_now_us >= result.window_end_time_us
                                      ? result_now_us - result.window_end_time_us : -1;
                ESP_LOGI(TAG, "MODEL EXPERIMENTAL gate=%" PRIu64 " anomaly=%" PRIu64
                         " lr=%" PRIu64 " errors=%" PRIu64 " invalidated=%" PRIu64
                         " valid=%d state=%d D=%.3f class=%s result_age_us=%" PRId64,
                         processing.gate_calls, processing.anomalies,
                         processing.classifier_calls, processing.model_failures,
                         processing.invalidated_results, result_current, (int)result.state,
                         result_current && result.score_valid ? result.distance : NAN,
                         class_name, result_age_us);

            }
        }
    }

    /* Only the UI writes the LCD, including the bounded final stop render. */
    if (lcd_begin_update()) {
        lcd_print_row(0x80, "DATA UNAVAILABLE");
        lcd_print_row(0xC0, "PIPELINE STOPPED");
        if (lcd_get_status() == ESP_OK) stats_increment_display_updates();
    }
    task_park(PIPELINE_UI_STOPPED_BIT);
}
