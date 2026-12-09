#include "data.h"
#include "mahalanobis_model.h"
#include "features_extraction.h"
#include "model.h" /* Generated definition: one final-build consumer only. */
#include "board.h"

#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#define TAG "Processing"
#define RMS_LOG_PERIOD_US (1000LL * 1000LL)
#define PROCESSING_STALE_TIMEOUT_US UART_STREAM_STALE_TIMEOUT_US
#define MODEL_CLASSES 11

/* Fill from an approved, reference-tested deployment contract, NOT sender
 * arrival timing. Zero settings keep inference unavailable during S4 tests.
 * The 21-feature draft is not yet the recovered training extractor. */
static const processing_model_config_t model_config = {.approved = false};
static SampleWindow_t g_window;
static processing_snapshot_t g_processing_snapshot;
static portMUX_TYPE processing_lock = portMUX_INITIALIZER_UNLOCKED;
/* Verified against the original-split exporter and generated weights/scaler. */
static const char *const class_names[MODEL_CLASSES] = {
    "AB", "ABC", "ABG", "AG", "BC", "BCG", "BG", "CA", "CAG", "CG", "Healthy",
};

_Static_assert(NUM_FEATURES == MODEL_FEATURES, "Feature dimensions disagree");
_Static_assert(NUM_CHANNELS == MODEL_CHANNELS, "Channel dimensions disagree");
_Static_assert(WINDOW_SIZE >= RATIO_WINDOW_SAMPLES, "History too small");

static TickType_t processing_ticks_at_least_one(uint32_t milliseconds) {
    TickType_t ticks = pdMS_TO_TICKS(milliseconds);
    return ticks > 0 ? ticks : 1;
}

static bool finite_channels(const float values[NUM_CHANNELS]) {
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(values[channel])) return false;
    }
    return true;
}

void window_init(SampleWindow_t *win) {
    if (win != NULL) sample_window_reset(win, 0);
}

void sample_window_reset(SampleWindow_t *win, uint64_t generation) {
    if (win == NULL) return;
    memset(win, 0, sizeof(*win));
    win->generation = generation;
}

bool sample_decode_units(const float raw[NUM_CHANNELS],
                         const float scales[NUM_CHANNELS],
                         float decoded[NUM_CHANNELS]) {
    if (raw == NULL || scales == NULL || decoded == NULL) return false;
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(raw[channel]) || !isfinite(scales[channel])) return false;
        decoded[channel] = raw[channel] * scales[channel];
        if (!isfinite(decoded[channel])) return false;
    }
    return true;
}

void sample_window_push(SampleWindow_t *win, const float point[NUM_CHANNELS]) {
    if (win == NULL || point == NULL || !finite_channels(point)) return;
    uint16_t index = win->head;
    bool replacing_valid_sample = win->count == WINDOW_SIZE;
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        double newest = (double)point[channel];
        if (replacing_valid_sample) {
            double oldest = (double)win->samples[index][channel];
            win->sum_sq[channel] += newest * newest - oldest * oldest;
        } else {
            win->sum_sq[channel] += newest * newest;
        }
        win->samples[index][channel] = point[channel];
    }
    ++win->head;
    if (win->head == WINDOW_SIZE) win->head = 0;
    if (win->count < WINDOW_SIZE) ++win->count;
}

bool sample_window_ready(const SampleWindow_t *win) {
    return win != NULL && win->count == WINDOW_SIZE;
}

bool sample_window_get_rms(const SampleWindow_t *win, float rms_out[NUM_CHANNELS]) {
    if (rms_out == NULL) return false;
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) rms_out[channel] = NAN;
    if (!sample_window_ready(win)) return false;
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(win->sum_sq[channel]) || win->sum_sq[channel] < 0.0) return false;
    }
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        rms_out[channel] = (float)sqrt(win->sum_sq[channel] / WINDOW_SIZE);
    }
    return finite_channels(rms_out);
}

void sample_window_update(SampleWindow_t *win, const float point[NUM_CHANNELS],
                           float rms_out[NUM_CHANNELS]) {
    sample_window_push(win, point);
    (void)sample_window_get_rms(win, rms_out);
}

uint16_t sample_window_copy_chronology(const SampleWindow_t *win,
                                       float out[][NUM_CHANNELS], uint16_t capacity) {
    if (win == NULL || out == NULL || capacity < win->count) return 0;
    uint16_t start = (win->count == WINDOW_SIZE) ? win->head : 0;
    for (uint16_t offset = 0; offset < win->count; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % WINDOW_SIZE);
        memcpy(out[offset], win->samples[index], sizeof(out[offset]));
    }
    return win->count;
}

void sample_window_recompute_sums(SampleWindow_t *win) {
    if (win == NULL) return;
    memset(win->sum_sq, 0, sizeof(win->sum_sq));
    uint16_t start = (win->count == WINDOW_SIZE) ? win->head : 0;
    for (uint16_t offset = 0; offset < win->count; ++offset) {
        uint16_t index = (uint16_t)((start + offset) % WINDOW_SIZE);
        for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
            double value = win->samples[index][channel];
            win->sum_sq[channel] += value * value;
        }
    }
}

static bool copy_latest_samples(const SampleWindow_t *window, uint16_t count,
                                float out[][NUM_CHANNELS]) {
    if (window == NULL || out == NULL || count == 0 ||
        count > window->count || count > WINDOW_SIZE) return false;
    uint16_t start = (uint16_t)((window->head + WINDOW_SIZE - count) % WINDOW_SIZE);
    for (uint16_t i = 0; i < count; ++i) {
        memcpy(out[i], window->samples[(start + i) % WINDOW_SIZE], sizeof(out[i]));
    }
    return true;
}

void processing_get_snapshot(processing_snapshot_t *out) {
    if (out == NULL) return;
    portENTER_CRITICAL(&processing_lock);
    *out = g_processing_snapshot;
    portEXIT_CRITICAL(&processing_lock);
}

static void publish_processing_snapshot(const SampleWindow_t *window,
                                         const float rms[NUM_CHANNELS], bool ready) {
    portENTER_CRITICAL(&processing_lock);
    g_processing_snapshot.ready = ready;
    g_processing_snapshot.count = window->count;
    g_processing_snapshot.generation = window->generation;
    g_processing_snapshot.last_ordinal = window->last_ordinal;
    g_processing_snapshot.last_accepted_time_us = window->last_accepted_time_us;
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        g_processing_snapshot.rms[channel] = ready ? rms[channel] : NAN;
    }
    portEXIT_CRITICAL(&processing_lock);
}

static void reset_processing_window(SampleWindow_t *window, uint64_t generation,
                                     const char *reason) {
    sample_window_reset(window, generation);
    portENTER_CRITICAL(&processing_lock);
    ++g_processing_snapshot.reset_count;
    portEXIT_CRITICAL(&processing_lock);
    publish_processing_snapshot(window, NULL, false);
    prediction_invalidate(generation, processing_model_config_valid(&model_config)
                          ? PREDICTION_REASON_INPUT : PREDICTION_REASON_CONTRACT);
    ESP_LOGI(TAG, "S4 reset generation=%" PRIu64 " reason=%s", generation, reason);
}

bool processing_model_config_valid(const processing_model_config_t *config) {
    if (config == NULL || !config->approved ||
        !isfinite(config->sample_rate_hz) || !isfinite(config->fundamental_hz) ||
        config->fundamental_hz <= 0.0 || config->sample_rate_hz <= 0.0 ||
        fabs(config->sample_rate_hz / config->fundamental_hz - RATIO_WINDOW_SAMPLES) > 1e-6 ||
        config->feature_samples < 3 || config->feature_samples > WINDOW_SIZE ||
        config->stride == 0 || config->max_age_us <= 0) return false;
    for (unsigned ch = 0; ch < NUM_CHANNELS; ++ch) {
        if (!isfinite(config->scales[ch]) || config->scales[ch] <= 0.0f) return false;
    }
    for (unsigned j = 0; j < NUM_FEATURES; ++j) {
        if (!isfinite(feature_mean[j]) || !isfinite(feature_scale[j]) ||
            feature_scale[j] <= 0.0) return false;
    }
    return true;
}

const char *model_class_name(int index) {
    return index >= 0 && index < MODEL_CLASSES ? class_names[index] : NULL;
}

bool model_predict(const double features[NUM_FEATURES], int *class_index) {
    if (class_index == NULL) return false;
    *class_index = -1;
    if (features == NULL) return false;
    double scaled[NUM_FEATURES], scores[MODEL_CLASSES];
    for (unsigned j = 0; j < NUM_FEATURES; ++j) {
        if (!isfinite(features[j]) || !isfinite(feature_mean[j]) ||
            !isfinite(feature_scale[j]) || feature_scale[j] <= 0.0) return false;
        scaled[j] = (features[j] - feature_mean[j]) / feature_scale[j];
        if (!isfinite(scaled[j])) return false;
    }
    score(scaled, scores);
    int best = 0;
    for (int j = 0; j < MODEL_CLASSES; ++j) {
        if (!isfinite(scores[j])) return false;
        if (scores[j] > scores[best]) best = j;
    }
    *class_index = best;
    return true;
}

bool prediction_result_current(const prediction_result_t *result,
                               const uart_rx_stats_t *health, int64_t now_us) {
    if (result == NULL || health == NULL || health->stream_stale ||
        result->generation != health->stream_generation ||
        health->last_accepted_time_us <= 0 || now_us < health->last_accepted_time_us ||
        now_us - health->last_accepted_time_us >= PROCESSING_STALE_TIMEOUT_US ||
        result->last_ordinal == 0 || result->last_ordinal > health->accepted_frames ||
        result->window_end_time_us <= 0 ||
        result->window_end_time_us > health->last_accepted_time_us ||
        result->completed_time_us < result->window_end_time_us ||
        now_us < result->completed_time_us || result->max_age_us <= 0 ||
        now_us - result->window_end_time_us >= result->max_age_us) return false;
    if (result->state == PREDICTION_CLASSIFIED) {
        return result->score_valid && isfinite(result->distance) &&
               model_class_name(result->class_index) != NULL;
    }
    if (result->state == PREDICTION_NON_ANOMALOUS ||
        result->state == PREDICTION_CLASSIFYING) {
        return result->score_valid && isfinite(result->distance) && result->class_index == -1;
    }
    return result->class_index == -1 &&
           (result->state == PREDICTION_WARMUP || result->state == PREDICTION_MODEL_ERROR);
}

/* One processing owner, fixed reusable scratch. Returns true for a completed
 * decision; false leaves an explicit warmup, pending, or error state in out. */
bool processing_evaluate_window(const SampleWindow_t *window,
                                const processing_model_config_t *config,
                                prediction_result_t *out) {
    if (out == NULL) return false;
    *out = (prediction_result_t){
        .state = PREDICTION_UNAVAILABLE, .reason = PREDICTION_REASON_CONTRACT,
        .class_index = -1, .distance = NAN,
    };
    if (window == NULL || !processing_model_config_valid(config)) return false;
    out->state = PREDICTION_WARMUP;
    out->reason = PREDICTION_REASON_NONE;
    out->generation = window->generation;
    out->last_ordinal = window->last_ordinal;
    out->window_end_time_us = window->last_accepted_time_us;
    out->max_age_us = config->max_age_us;
    if (window->count < RATIO_WINDOW_SAMPLES) return false;
    out->ratio_first_ordinal = window->last_ordinal - RATIO_WINDOW_SAMPLES + 1;

    static float ratio_samples[RATIO_WINDOW_SAMPLES][NUM_CHANNELS];
    static float feature_samples[WINDOW_SIZE][NUM_CHANNELS];
    if (!copy_latest_samples(window, RATIO_WINDOW_SAMPLES, ratio_samples)) return false;
    bool anomaly = false;
    portENTER_CRITICAL(&processing_lock);
    ++g_processing_snapshot.gate_calls;
    portEXIT_CRITICAL(&processing_lock);
    if (!ratio_model_score(ratio_samples, &out->distance, &anomaly)) {
        out->state = PREDICTION_MODEL_ERROR;
        out->reason = PREDICTION_REASON_MODEL;
        return false;
    }
    out->score_valid = true;
    if (!anomaly) {
        out->state = PREDICTION_NON_ANOMALOUS;
        return true;
    }
    portENTER_CRITICAL(&processing_lock);
    ++g_processing_snapshot.anomalies;
    portEXIT_CRITICAL(&processing_lock);
    out->state = PREDICTION_CLASSIFYING;
    if (window->count < config->feature_samples) return false;
    out->feature_first_ordinal = window->last_ordinal - config->feature_samples + 1;
    double features[NUM_FEATURES];
    if (!copy_latest_samples(window, config->feature_samples, feature_samples) ||
        !processing_features(feature_samples, config->feature_samples,
                             config->sample_rate_hz, config->fundamental_hz, features)) {
        out->state = PREDICTION_MODEL_ERROR;
        out->reason = PREDICTION_REASON_FEATURES;
        return false;
    }
    portENTER_CRITICAL(&processing_lock);
    ++g_processing_snapshot.classifier_calls;
    portEXIT_CRITICAL(&processing_lock);
    if (!model_predict(features, &out->class_index)) {
        out->state = PREDICTION_MODEL_ERROR;
        out->reason = PREDICTION_REASON_MODEL;
        return false;
    }
    out->state = PREDICTION_CLASSIFIED;
    return true;
}

void processing_task(void *pvParameters) {
    (void)pvParameters;
    SampleWindow_t *window = &g_window;
    portENTER_CRITICAL(&processing_lock);
    g_processing_snapshot = (processing_snapshot_t){0};
    portEXIT_CRITICAL(&processing_lock);
    window_init(window);
    reset_processing_window(window, 0, "startup");

    const bool model_enabled = processing_model_config_valid(&model_config);
    const float diagnostic_scales[NUM_CHANNELS] = {1, 1, 1, 1, 1, 1};
    const float *scales = model_enabled ? model_config.scales : diagnostic_scales;
    int64_t last_rms_log_us = 0;
    uint64_t last_evaluation_ordinal = 0;
    uint64_t evaluation_generation = UINT64_MAX;
    if (!model_enabled) ESP_LOGI(TAG, "Inference unavailable: model input contract not approved");

    if (processing_task_wait_for_start()) {
        while (!processing_task_should_stop()) {
            sample_message_t message;
            if (!processing_receive_sample(&message, processing_ticks_at_least_one(10))) {
                uart_rx_stats_t health;
                if (uart_get_rx_stats(&health) == ESP_OK && window->count != 0 &&
                    (health.stream_stale || window->generation != health.stream_generation ||
                     esp_timer_get_time() - health.last_accepted_time_us >= PROCESSING_STALE_TIMEOUT_US)) {
                    reset_processing_window(window, health.stream_generation, "stale input");
                }
                continue;
            }

            uart_rx_stats_t health;
            if (uart_get_rx_stats(&health) != ESP_OK) {
                reset_processing_window(window, window->generation, "health unavailable");
                processing_record_obsolete();
                continue;
            }
            if (health.stream_stale || message.generation != health.stream_generation) {
                if (window->count != 0 &&
                    (health.stream_stale || window->generation != health.stream_generation)) {
                    reset_processing_window(window, health.stream_generation, "obsolete or stale input");
                }
                processing_record_obsolete();
                continue;
            }

            int64_t now_us = esp_timer_get_time();
            if (message.accepted_time_us <= 0 || now_us < message.accepted_time_us ||
                now_us - message.accepted_time_us >= PROCESSING_STALE_TIMEOUT_US) {
                reset_processing_window(window, health.stream_generation, "expired sample");
                processing_record_obsolete();
                continue;
            }
            if (window->count == 0 || window->generation != message.generation) {
                reset_processing_window(window, message.generation, "new generation");
            } else if (message.accepted_ordinal != window->last_ordinal + 1) {
                reset_processing_window(window, message.generation, "ordinal discontinuity");
                last_evaluation_ordinal = 0;
            }

            float raw[NUM_CHANNELS] = {
                message.sample.va, message.sample.vb, message.sample.vc,
                message.sample.ia, message.sample.ib, message.sample.ic,
            };
            float decoded[NUM_CHANNELS];
            if (!sample_decode_units(raw, scales, decoded)) {
                reset_processing_window(window, health.stream_generation, "invalid sample");
                portENTER_CRITICAL(&processing_lock);
                ++g_processing_snapshot.rejected_count;
                portEXIT_CRITICAL(&processing_lock);
                processing_record_obsolete();
                continue;
            }
            sample_window_push(window, decoded);
            window->last_ordinal = message.accepted_ordinal;
            window->last_accepted_time_us = message.accepted_time_us;
            if (window->last_ordinal % WINDOW_SIZE == 0) sample_window_recompute_sums(window);

            float rms[NUM_CHANNELS];
            bool ready = sample_window_get_rms(window, rms);
            publish_processing_snapshot(window, rms, ready);
            if (ready && (last_rms_log_us == 0 || now_us - last_rms_log_us >= RMS_LOG_PERIOD_US)) {
                last_rms_log_us = now_us;
                ESP_LOGI(TAG, "S4 RMS generation=%" PRIu64 " ordinal=%" PRIu64
                         " Va=%0.3f Vb=%0.3f Vc=%0.3f Ia=%0.3f Ib=%0.3f Ic=%0.3f",
                         window->generation, window->last_ordinal,
                         rms[0], rms[1], rms[2], rms[3], rms[4], rms[5]);
            }

            if (!model_enabled) continue;
            if (evaluation_generation != window->generation || window->count < RATIO_WINDOW_SAMPLES) {
                evaluation_generation = window->generation;
                last_evaluation_ordinal = 0;
            }
            if (last_evaluation_ordinal != 0 &&
                window->last_ordinal - last_evaluation_ordinal < model_config.stride) continue;

            prediction_result_t result;
            /* Withdraw any older class before evaluating a new candidate. */
            prediction_invalidate(window->generation, PREDICTION_REASON_INPUT);
            processing_evaluate_window(window, &model_config, &result);
            result.completed_time_us = esp_timer_get_time();
            if (window->count >= RATIO_WINDOW_SAMPLES) last_evaluation_ordinal = window->last_ordinal;
            if (result.state == PREDICTION_MODEL_ERROR) {
                prediction_invalidate(window->generation, result.reason);
                portENTER_CRITICAL(&processing_lock);
                ++g_processing_snapshot.model_failures;
                portEXIT_CRITICAL(&processing_lock);
            }
            if (!prediction_publish_result(&result)) {
                portENTER_CRITICAL(&processing_lock);
                ++g_processing_snapshot.invalidated_results;
                portEXIT_CRITICAL(&processing_lock);
            }
        }
    }
    prediction_invalidate(window->generation, PREDICTION_REASON_STOP);
    processing_task_park();
}
