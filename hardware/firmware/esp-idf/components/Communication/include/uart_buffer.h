#ifndef UART_BUFFER_H
#define UART_BUFFER_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

/* Raw signed counts, not engineering-unit volts/amperes. */
typedef struct {
    uint8_t seq;
    int16_t va, vb, vc;
    int16_t ia, ib, ic;
} decoded_sample_t;

typedef struct {
    decoded_sample_t sample;
    uint64_t generation;
    uint64_t accepted_ordinal;
    int64_t accepted_time_us;
} sample_message_t;

typedef struct {
    uint64_t rx_bytes;
    uint64_t valid_frames;          // CRC-valid frames
    uint64_t accepted_frames;       // nonduplicate frames accepted
    uint64_t duplicate_frames;
    uint64_t crc_failures;
    uint64_t resync_bytes;          // parser byte resynchronization
    uint64_t sequence_discontinuities;
    uint64_t uart_errors;
    uint64_t input_discards;
    uint64_t stale_transitions;
    uint64_t display_updates;
    uint64_t api_errors;
    uint64_t mailbox_errors;
    uint64_t queued_samples;
    uint64_t queue_drops;
    uint64_t consumed_samples;
    uint64_t obsolete_samples;
    uint32_t queue_high_water;
    uint32_t rx_high_water;
    int64_t last_accepted_time_us;
    uint64_t stream_generation;
    bool stream_stale;
} uart_rx_stats_t;

/* Lifecycle functions are serialized by the startup/control task. */
esp_err_t pipeline_init(void);
esp_err_t pipeline_start(void);
esp_err_t pipeline_stop(void);

/* Sole initializer for the final UART driver. */
esp_err_t RX_RING_BUFFER_Init(void);

/* Created and controlled by pipeline_start/pipeline_stop only. */
void uart_Ring_Buffer_task(void *pvParameters);
void lcd_prediction_task(void *pvParameters);

/* Coherent snapshot; counters reset at successful pipeline_init(). */
esp_err_t uart_get_rx_stats(uart_rx_stats_t *out);

#endif
