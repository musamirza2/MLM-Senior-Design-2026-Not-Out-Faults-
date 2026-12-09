#ifndef DATA_H
#define DATA_H

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "uart_buffer.h"

#define WINDOW_SIZE 80
#define NUM_CHANNELS 6
#define NUM_FEATURES 21

typedef struct {
    float samples[WINDOW_SIZE][NUM_CHANNELS];
    double sum_sq[NUM_CHANNELS];
    uint16_t head;
    uint16_t count;
    uint64_t generation;
    uint64_t last_ordinal;
    int64_t last_accepted_time_us;
} SampleWindow_t;

typedef struct {
    bool ready;
    uint16_t count;
    uint64_t generation;
    uint64_t last_ordinal;
    int64_t last_accepted_time_us;
    float rms[NUM_CHANNELS];
    uint64_t reset_count;
    uint64_t rejected_count;
    uint64_t gate_calls;
    uint64_t anomalies;
    uint64_t classifier_calls;
    uint64_t model_failures;
    uint64_t invalidated_results;
} processing_snapshot_t;

/* Immutable deployment contract. Approval is separate from numeric validity.
 * Defaults in data.c deliberately remain unapproved until reference parity. */
typedef struct {
    bool approved;
    double sample_rate_hz;
    double fundamental_hz;
    uint16_t feature_samples;
    uint16_t stride;
    float scales[NUM_CHANNELS];
    int64_t max_age_us;
} processing_model_config_t;

bool processing_model_config_valid(const processing_model_config_t *config);
bool processing_evaluate_window(const SampleWindow_t *win,
                                const processing_model_config_t *config,
                                prediction_result_t *out);
const char *model_class_name(int index);
bool model_predict(const double features[NUM_FEATURES], int *class_index);
bool prediction_result_current(const prediction_result_t *result,
                               const uart_rx_stats_t *health, int64_t now_us);

void window_init(SampleWindow_t *win);
void sample_window_reset(SampleWindow_t *win, uint64_t generation);
bool sample_decode_units(const float raw[NUM_CHANNELS],
                         const float scales[NUM_CHANNELS],
                         float decoded[NUM_CHANNELS]);
void sample_window_push(SampleWindow_t *win, const float point[NUM_CHANNELS]);
bool sample_window_ready(const SampleWindow_t *win);
bool sample_window_get_rms(const SampleWindow_t *win,
                           float rms_out[NUM_CHANNELS]);
void sample_window_update(SampleWindow_t *win,
                          const float point[NUM_CHANNELS],
                          float rms_out[NUM_CHANNELS]);
uint16_t sample_window_copy_chronology(const SampleWindow_t *win,
                                       float out[][NUM_CHANNELS],
                                       uint16_t capacity);
void sample_window_recompute_sums(SampleWindow_t *win);

void processing_task(void *pvParameters);
void processing_get_snapshot(processing_snapshot_t *out);

/* Lifecycle hooks implemented by uart_buffer.c for the processing worker. */
bool processing_task_wait_for_start(void);
bool processing_task_should_stop(void);
void processing_task_park(void);
bool processing_receive_sample(sample_message_t *message, TickType_t wait);
void processing_record_obsolete(void);

#endif
