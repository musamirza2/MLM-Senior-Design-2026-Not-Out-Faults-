#include "data.h"
#include "mahalanobis_model.h"


#include <inttypes.h>
#include <math.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

#define TAG "Processing"
#define RMS_LOG_PERIOD_US (1000LL * 1000LL)
#define PROCESSING_STALE_TIMEOUT_US (50LL * 1000LL)
#define RATIO_WINDOW_SAMPLES 16

static TickType_t processing_ticks_at_least_one(uint32_t milliseconds) {
    TickType_t ticks = pdMS_TO_TICKS(milliseconds);
    return ticks > 0 ? ticks : 1;
}

static processing_snapshot_t g_processing_snapshot;
static portMUX_TYPE processing_lock = portMUX_INITIALIZER_UNLOCKED;

static bool finite_channels(const float values[NUM_CHANNELS]) {
    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(values[channel])) {
            return false;
        }
    }
    return true;
}

void window_init(SampleWindow_t *win) {
    if (win != NULL) {
        sample_window_reset(win, 0);
    }
}

void sample_window_reset(SampleWindow_t *win, uint64_t generation) {
    if (win == NULL) {
        return;
    }

    memset(win, 0, sizeof(*win));
    win->generation = generation;
}

bool sample_decode_units(const float raw[NUM_CHANNELS],
                         const float scales[NUM_CHANNELS],
                         float decoded[NUM_CHANNELS]) {
    if (raw == NULL || scales == NULL || decoded == NULL) {
        return false;
    }

    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(raw[channel]) || !isfinite(scales[channel])) {
            return false;
        }
        decoded[channel] = raw[channel] * scales[channel];
        if (!isfinite(decoded[channel])) {
            return false;
        }
    }
    return true;
}

void sample_window_push(SampleWindow_t *win, const float point[NUM_CHANNELS]) {
    if (win == NULL || point == NULL || !finite_channels(point)) {
        return;
    }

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
    if (win->head == WINDOW_SIZE) {
        win->head = 0;
    }
    if (win->count < WINDOW_SIZE) {
        ++win->count;
    }
}

bool sample_window_ready(const SampleWindow_t *win) {
    return win != NULL && win->count == WINDOW_SIZE;
}

bool sample_window_get_rms(const SampleWindow_t *win,
                           float rms_out[NUM_CHANNELS]) {
    if (win == NULL || rms_out == NULL || !sample_window_ready(win)) {
        if (rms_out != NULL) {
            for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
                rms_out[channel] = NAN;
            }
        }
        return false;
    }

    for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
        if (!isfinite(win->sum_sq[channel]) || win->sum_sq[channel] < 0.0) {
            rms_out[channel] = NAN;
            return false;
        }
        rms_out[channel] = sqrtf((float)(win->sum_sq[channel] / WINDOW_SIZE));
        if (!isfinite(rms_out[channel])) {
            return false;
        }
    }
    return true;
}

void sample_window_update(SampleWindow_t *win,
                          const float point[NUM_CHANNELS],
                          float rms_out[NUM_CHANNELS]) {
    sample_window_push(win, point);
    (void)sample_window_get_rms(win, rms_out);
}

uint16_t sample_window_copy_chronology(const SampleWindow_t *win,
                                       float out[][NUM_CHANNELS],
                                       uint16_t capacity) {
    if (win == NULL || out == NULL || capacity < win->count) {
        return 0;
    }

    uint16_t start = (win->count == WINDOW_SIZE) ? win->head : 0;
    for (uint16_t offset = 0; offset < win->count; ++offset) {
        uint16_t index = (uint16_t)(start + offset);
        if (index >= WINDOW_SIZE) {
            index = (uint16_t)(index - WINDOW_SIZE);
        }
        memcpy(out[offset], win->samples[index],
               sizeof(float) * NUM_CHANNELS);
    }
    return win->count;
}

void sample_window_recompute_sums(SampleWindow_t *win) {
    if (win == NULL) {
        return;
    }

    memset(win->sum_sq, 0, sizeof(win->sum_sq));
    uint16_t start = (win->count == WINDOW_SIZE) ? win->head : 0;
    for (uint16_t offset = 0; offset < win->count; ++offset) {
        uint16_t index = (uint16_t)(start + offset);
        if (index >= WINDOW_SIZE) {
            index = (uint16_t)(index - WINDOW_SIZE);
        }
        for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
            double value = win->samples[index][channel];
            win->sum_sq[channel] += value * value;
        }
    }
}

void processing_get_snapshot(processing_snapshot_t *out) {
    if (out == NULL) {
        return;
    }

    portENTER_CRITICAL(&processing_lock);
    *out = g_processing_snapshot;
    portEXIT_CRITICAL(&processing_lock);
}

static void publish_processing_snapshot(const SampleWindow_t *window,
                                        const float rms[NUM_CHANNELS],
                                        bool ready) {
    portENTER_CRITICAL(&processing_lock);
    g_processing_snapshot.ready = ready;
    g_processing_snapshot.count = window->count;
    g_processing_snapshot.generation = window->generation;
    g_processing_snapshot.last_ordinal = window->last_ordinal;
    g_processing_snapshot.last_accepted_time_us = window->last_accepted_time_us;
    if (ready) {
        memcpy(g_processing_snapshot.rms, rms, sizeof(g_processing_snapshot.rms));
    } else {
        for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
            g_processing_snapshot.rms[channel] = NAN;
        }
    }
    portEXIT_CRITICAL(&processing_lock);
}

static void reset_processing_window(SampleWindow_t *window,
                                    uint64_t generation,
                                    const char *reason) {
    sample_window_reset(window, generation);
    portENTER_CRITICAL(&processing_lock);
    ++g_processing_snapshot.reset_count;
    portEXIT_CRITICAL(&processing_lock);
    publish_processing_snapshot(window, NULL, false);
    ESP_LOGI(TAG, "S4 reset generation=%" PRIu64 " reason=%s",
             generation, reason != NULL ? reason : "unspecified");
}

static bool copy_latest_ratio_samples(
    const SampleWindow_t *window,
    float out[RATIO_WINDOW_SAMPLES][NUM_CHANNELS])
{
    if (window == NULL ||
        out == NULL ||
        window->count < RATIO_WINDOW_SAMPLES) {
        return false;
    }

    uint16_t start;

    if (window->count < WINDOW_SIZE) {
        start = (uint16_t)(window->count - RATIO_WINDOW_SAMPLES);
    } else {
        start = (uint16_t)(
            (window->head + WINDOW_SIZE - RATIO_WINDOW_SAMPLES)
            % WINDOW_SIZE);
    }

    for (uint16_t i = 0; i < RATIO_WINDOW_SAMPLES; ++i) {
        uint16_t index = (uint16_t)(
            (start + i) % WINDOW_SIZE);

        for (unsigned channel = 0; channel < NUM_CHANNELS; ++channel) {
            out[i][channel] = window->samples[index][channel];
        }
    }

    return true;
}


void processing_task(void *pvParameters) {
    (void)pvParameters;

    SampleWindow_t window;
    window_init(&window);
    reset_processing_window(&window, 0, "startup");

    /* S4 is count-only until approved physical channel scales are supplied. */
    const float scales[NUM_CHANNELS] = {1.0f, 1.0f, 1.0f,
                                        1.0f, 1.0f, 1.0f};
    int64_t last_rms_log_us = 0;

    if (processing_task_wait_for_start()) {
        while (!processing_task_should_stop()) {
            sample_message_t message;
            if (!processing_receive_sample(&message,
                                           processing_ticks_at_least_one(10))) {
                uart_rx_stats_t health;
                if (uart_get_rx_stats(&health) == ESP_OK && health.stream_stale &&
                    window.count != 0) {
                    reset_processing_window(&window,
                                            health.stream_generation,
                                            "stale input");
                }
                continue;
            }

            uart_rx_stats_t health;
            if (uart_get_rx_stats(&health) != ESP_OK) {
                processing_record_obsolete();
                continue;
            }

            if (health.stream_stale ||
                message.generation != health.stream_generation) {
                if (window.count != 0 &&
                    window.generation != health.stream_generation) {
                    reset_processing_window(&window,
                                            health.stream_generation,
                                            health.stream_stale
                                                ? "stale input"
                                                : "obsolete generation");
                }
                processing_record_obsolete();
                continue;
            }

            int64_t now_us = esp_timer_get_time();
            if (message.accepted_time_us <= 0 ||
                now_us < message.accepted_time_us ||
                now_us - message.accepted_time_us >= PROCESSING_STALE_TIMEOUT_US) {
                if (window.count != 0) {
                    reset_processing_window(&window, health.stream_generation,
                                            "expired sample");
                }
                processing_record_obsolete();
                continue;
            }

            if (window.count == 0 || window.generation != message.generation) {
                reset_processing_window(&window, message.generation,
                                        "new generation");
            } else if (message.accepted_ordinal != window.last_ordinal + 1) {
                reset_processing_window(&window, message.generation,
                                        "ordinal discontinuity");
            }

            float raw[NUM_CHANNELS] = {
                (float)message.sample.va,
                (float)message.sample.vb,
                (float)message.sample.vc,
                (float)message.sample.ia,
                (float)message.sample.ib,
                (float)message.sample.ic,
            };
            float decoded[NUM_CHANNELS];
            if (!sample_decode_units(raw, scales, decoded)) {
                processing_record_obsolete();
                continue;
            }

            sample_window_push(&window, decoded);
            window.last_ordinal = message.accepted_ordinal;
            window.last_accepted_time_us = message.accepted_time_us;

            float rms[NUM_CHANNELS];
            bool ready = sample_window_get_rms(&window, rms);
            publish_processing_snapshot(&window, rms, ready);

            if (ready && (last_rms_log_us == 0 ||
                          now_us - last_rms_log_us >= RMS_LOG_PERIOD_US)) {
                last_rms_log_us = now_us;
                ESP_LOGI(TAG,
                         "S4 RMS generation=%" PRIu64
                         " ordinal=%" PRIu64
                         " Va=%0.3f Vb=%0.3f Vc=%0.3f"
                         " Ia=%0.3f Ib=%0.3f Ic=%0.3f",
                         window.generation, window.last_ordinal,
                         rms[0], rms[1], rms[2], rms[3], rms[4], rms[5]);
            }

            float ratio_samples[RATIO_WINDOW_SAMPLES][NUM_CHANNELS];
            double ratio_distance;
            bool ratio_anomaly;

            bool copied = copy_latest_ratio_samples(&window, ratio_samples);

            if (!copied) {
                ESP_LOGI(
                    "MODEL",
                    "Mahalanobis waiting: window_count=%u required=%u generation=%" PRIu64,
                    window.count,
                    RATIO_WINDOW_SAMPLES,
                    window.generation);
            } else {
                bool scored = ratio_model_score(
                ratio_samples,
                &ratio_distance,
                &ratio_anomaly);

                ESP_LOGI(
                    "MODEL",
                    "Mahalanobis call: scored=%s distance=%f anomaly=%s",
                    scored ? "yes" : "no",
                    scored ? ratio_distance : -1.0,
                    scored && ratio_anomaly ? "YES" : "NO");
            }
        }
    }

    processing_task_park();
}



// Extend rms values to add 21 more features
/* Add these features:
send_v_rms_a_v send_v_rms_c_v send_v_rms_b_v 
send_v1_rms_v send_v2_rms_v send_v0_rms_v 
send_i_rms_a_a send_i_rms_b_a send_i_rms_c_a 
send_i0_rms_a send_i1_rms_a send_i2_rms_a 
send_z_magnitude_c_ohm send_z_magnitude_a_ohm send_z_magnitude_b_ohm 
send_i_rms_imbalance_pct send_v_rms_imbalance_pct 
send_i2_i1_ratio send_i0_i1_ratio 
send_v2_v1_ratio send_v0_v1_ratio

*/
/*
void processing_features(SampleWindow_t *window, float features[NUM_FEATURES]) {
    if (window == NULL || features == NULL) {
        return;
    }

    features[0] = phase_rms[0];
    features[1] = phase_rms[1];
    features[2] = phase_rms[2];
    features[3] = phase_rms[3];
    features[4] = phase_rms[4];
    features[5] = phase_rms[5];


}


 */