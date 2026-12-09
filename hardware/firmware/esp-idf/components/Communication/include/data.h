#ifndef DATA_H
#define DATA_H

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "uart_buffer.h"
#include "mahalanobis_model.h"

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
} processing_snapshot_t;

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

// Make prediction
void pred_sample(SampleWindow_t *win);

#endif

