/* HOST ONLY: include actual processing source to inspect bounded private
 * history/counters. IDF shims do not simulate scheduling or LCD hardware. */
#include <assert.h>
#include <complex.h>
#include <stdio.h>
#include "data.c"

#define PI 3.14159265358979323846

int64_t esp_timer_get_time(void) { return 1000000; }
bool processing_task_wait_for_start(void) { return false; }
bool processing_task_should_stop(void) { return true; }
void processing_task_park(void) {}
bool processing_receive_sample(sample_message_t *m, TickType_t wait) {
    (void)m; (void)wait; return false;
}
void processing_record_obsolete(void) {}
void prediction_invalidate(uint64_t generation, prediction_reason_t reason) {
    (void)generation; (void)reason;
}
bool prediction_publish_result(const prediction_result_t *result) { (void)result; return false; }
esp_err_t uart_get_rx_stats(uart_rx_stats_t *out) { (void)out; return ESP_OK; }

static void near(double actual, double expected, double tolerance) {
    if (!isfinite(actual) || fabs(actual - expected) > tolerance) {
        fprintf(stderr, "actual %.12g expected %.12g tolerance %.12g\n", actual, expected, tolerance);
        assert(false);
    }
}

static void test_window(void) {
    SampleWindow_t w;
    window_init(&w);
    float rms[6], chronological[WINDOW_SIZE][6];
    assert(!sample_window_get_rms(&w, rms));
    for (unsigned ch = 0; ch < 6; ++ch) assert(isnan(rms[ch]));
    for (unsigned n = 1; n <= 4 * WINDOW_SIZE + 7; ++n) {
        float point[6];
        for (unsigned ch = 0; ch < 6; ++ch) point[ch] = (float)n + ch;
        sample_window_push(&w, point);
        if (n < WINDOW_SIZE) assert(!sample_window_ready(&w));
        else {
            assert(sample_window_get_rms(&w, rms));
            assert(sample_window_copy_chronology(&w, chronological, WINDOW_SIZE) == WINDOW_SIZE);
            for (unsigned ch = 0; ch < 6; ++ch) {
                double sum = 0;
                for (unsigned k = 0; k < WINDOW_SIZE; ++k) {
                    double expected = n - WINDOW_SIZE + 1 + k + ch;
                    near(chronological[k][ch], expected, 0);
                    sum += expected * expected;
                }
                near(rms[ch], sqrt(sum / WINDOW_SIZE), 0.00005);
            }
        }
    }
    sample_window_recompute_sums(&w);
    sample_window_reset(&w, 9);
    assert(w.generation == 9 && w.count == 0 && w.head == 0);
    float bad[6] = {NAN, 1, 1, 1, 1, 1};
    sample_window_push(&w, bad);
    assert(w.count == 0);
    assert(!sample_decode_units(bad, bad, bad));
    assert(!sample_window_get_rms(&w, rms));
    puts("PASS: warmup, four wraps, chronology, RMS, reset, invalid input");
}

static void test_feature_draft(void) {
    /* Analytic fundamental-RMS fixture for the EXISTING draft convention,
     * not proof of parity with the missing training feature generator. */
    float samples[80][6];
    const double amplitudes[6] = {100, 120, 80, 10, 20, 40};
    for (unsigned n = 0; n < 80; ++n) {
        for (unsigned ch = 0; ch < 6; ++ch) {
            double phase = ch % 3 == 0 ? 0 : (ch % 3 == 1 ? -2 * PI / 3 : 2 * PI / 3);
            samples[n][ch] = (float)(1000 + sqrt(2.0) * amplitudes[ch] * cos(2 * PI * n / 16 + phase));
        }
    }
    double features[21];
    assert(processing_features(samples, 80, 960, 60, features));
    const double vn = 20.0 / sqrt(3.0), in = sqrt(700.0) / 3.0;
    const double expected[21] = {
        100, 120, 80, 100, vn, vn, 10, 20, 40, 70.0 / 3.0, in,
        2, 10, 6, in, 100.0 * 30 / (70.0 / 3.0), 40,
        in / (70.0 / 3.0), in / (70.0 / 3.0), vn / 100, vn / 100,
    };
    for (unsigned j = 0; j < 21; ++j) near(features[j], expected[j], 0.001);
    samples[2][5] = INFINITY;
    assert(!processing_features(samples, 80, 960, 60, features));
    for (unsigned j = 0; j < 21; ++j) assert(isnan(features[j]));
    memset(samples, 0, sizeof(samples));
    assert(!processing_features(samples, 80, 960, 60, features));
    assert(!processing_features(samples, 80, NAN, 60, features));
    puts("PASS: diagnostic 21-feature math/order, impedance C/A/B, DC fit, numerical failures");
}

static void fill_ratio_window(SampleWindow_t *w, unsigned count, bool anomalous) {
    /* Inverse sequence transform; common negative-exponent ABC convention. */
    const double complex alpha = cexp(I * 2 * PI / 3);
    double complex phases[6];
    for (unsigned group = 0; group < 2; ++group) {
        double one = group == 0 ? 100 : 10;
        double zero = one * (group == 0 ? 0.000544052129766523 :
                            (anomalous ? 0.2 : 0.008444729392038800));
        double two = one * (group == 0 ? 0.020778521575550580 : 0.053903633807777800);
        phases[group * 3] = zero + one + two;
        phases[group * 3 + 1] = zero + conj(alpha) * one + alpha * two;
        phases[group * 3 + 2] = zero + alpha * one + conj(alpha) * two;
    }
    sample_window_reset(w, 7);
    for (unsigned n = 0; n < count; ++n) {
        float point[6];
        for (unsigned ch = 0; ch < 6; ++ch) {
            point[ch] = (float)(sqrt(2.0) * creal(phases[ch] * cexp(I * 2 * PI * n / 16)));
        }
        sample_window_push(w, point);
        w->last_ordinal = n + 1;
        w->last_accepted_time_us = 900000;
    }
}

static void test_gate(void) {
    SampleWindow_t w;
    prediction_result_t result;
    fill_ratio_window(&w, 15, false);
    assert(!processing_evaluate_window(&w, &result));
    assert(result.state == PREDICTION_WARMUP && result.class_index == -1);
    fill_ratio_window(&w, 16, false);
    assert(processing_evaluate_window(&w, &result));
    assert(result.state == PREDICTION_NON_ANOMALOUS && result.class_index == -1);
    assert(result.distance < 0.001);
    assert(g_processing_snapshot.classifier_calls == 0);
    float ratio_samples[RATIO_WINDOW_SAMPLES][6];
    assert(copy_latest_samples(&w, RATIO_WINDOW_SAMPLES, ratio_samples));
    ratio_samples[0][0] = NAN;
    double distance = 0;
    bool anomaly = true;
    assert(!ratio_model_score(ratio_samples, &distance, &anomaly));
    assert(isnan(distance) && !anomaly);
    fill_ratio_window(&w, 16, true);
    assert(!processing_evaluate_window(&w, &result));
    assert(result.state == PREDICTION_CLASSIFYING && result.class_index == -1);
    assert(g_processing_snapshot.classifier_calls == 0);
    fill_ratio_window(&w, 3 * WINDOW_SIZE + 5, true);
    assert(processing_evaluate_window(&w, &result));
    assert(result.state == PREDICTION_CLASSIFIED && model_class_name(result.class_index));
    assert(result.ratio_first_ordinal == w.last_ordinal - 15);
    assert(result.feature_first_ordinal == w.last_ordinal - 79);
    assert(g_processing_snapshot.classifier_calls == 1);
    w.samples[w.head][0] = NAN;
    /* The corrupt oldest slot belongs to the feature window, not latest 16. */
    assert(!processing_evaluate_window(&w, &result));
    assert(result.state == PREDICTION_MODEL_ERROR && result.class_index == -1);
    assert(g_processing_snapshot.classifier_calls == 1);
    assert(!processing_evaluate_window(NULL, &result));
    assert(result.state == PREDICTION_UNAVAILABLE && result.class_index == -1);
    int label = -1;
    assert(model_predict(feature_mean, &label) && label == 2);
    assert(strcmp(model_class_name(label), "ABG") == 0);
    assert(model_class_name(-1) == NULL && model_class_name(11) == NULL);
    double bad[21] = {NAN};
    assert(!model_predict(bad, &label) && label == -1);
    puts("PASS: gate bypass, anomaly/refill, wrapped views, model errors, scaler, labels");
}

static void test_validity(void) {
    uart_rx_stats_t health = {
        .stream_generation = 7, .accepted_frames = 100,
        .last_accepted_time_us = 990000,
    };
    prediction_result_t result = {
        .state = PREDICTION_CLASSIFIED, .generation = 7, .last_ordinal = 80,
        .window_end_time_us = 950000, .completed_time_us = 980000,
        .score_valid = true, .distance = 4, .class_index = 2,
    };
    assert(prediction_result_current(&result, &health, 1000000));
    assert(!prediction_result_current(&result, &health, 1300000));
    ++health.stream_generation;
    assert(!prediction_result_current(&result, &health, 1000000));
    --health.stream_generation;
    health.stream_stale = true;
    assert(!prediction_result_current(&result, &health, 1000000));
    health.stream_stale = false;
    result.class_index = 11;
    assert(!prediction_result_current(&result, &health, 1000000));
    result.class_index = 2;
    result.completed_time_us = 1000001;
    assert(!prediction_result_current(&result, &health, 1000000));
    result.completed_time_us = 980000;
    result.window_end_time_us = 990001;
    assert(!prediction_result_current(&result, &health, 1000000));
    puts("PASS: bounded lag allowed; stale/generation/age/future/invalid-label rejected");
}

static void test_prototype_waveforms(void) {
    /* Host equivalent of the MATLAB scenarios, including quantization and
     * firmware unit conversion. This does not execute MATLAB or a UART. */
    const char *names[] = {"HEALTHY", "AG_FAULT", "BC_FAULT", "ABC_FAULT"};
    const double voltages[4][3] = {{1, 1, 1}, {.25, .97, .97}, {.99, .45, .45}, {.2, .2, .2}};
    const double currents[4][3] = {{.8, .8, .8}, {2.15, .82, .82}, {.8, 2.10, 2.10}, {2.15, 2.15, 2.15}};
    const double phase[3] = {0, -2 * PI / 3, 2 * PI / 3};
    for (unsigned mode = 0; mode < 4; ++mode) {
        SampleWindow_t w;
        sample_window_reset(&w, 3);
        for (unsigned n = 0; n < WINDOW_SIZE; ++n) {
            double theta = 2 * PI * MODEL_FUNDAMENTAL_HZ * n / MODEL_SAMPLE_RATE_HZ;
            double instantaneous[6];
            for (unsigned ch = 0; ch < 3; ++ch) {
                instantaneous[ch] = sqrt(2.0) * voltages[mode][ch] * sin(theta + phase[ch]);
                double lag = mode == 3 ? PI / 3 : PI / 6;
                instantaneous[ch + 3] = sqrt(2.0) * currents[mode][ch] * sin(theta + phase[ch] - lag);
            }
            if (mode == 1) instantaneous[3] = sqrt(2.0) * 2.15 * sin(theta - PI / 3);
            if (mode == 2) {
                instantaneous[4] = sqrt(2.0) * 2.10 * sin(theta - PI / 2);
                instantaneous[5] = -instantaneous[4];
            }
            float raw[6], decoded[6];
            for (unsigned ch = 0; ch < 6; ++ch) {
                raw[ch] = (float)round(instantaneous[ch] * MODEL_COUNTS_PER_PU);
                assert(raw[ch] >= -32768 && raw[ch] <= 32767);
            }
            assert(sample_decode_units(raw, channel_scales, decoded));
            sample_window_push(&w, decoded);
            w.last_ordinal = n + 1;
            w.last_accepted_time_us = 900000;
        }
        float rms[6];
        assert(sample_window_get_rms(&w, rms));
        if (mode == 0) {
            for (unsigned ch = 0; ch < 3; ++ch) {
                near(rms[ch], MODEL_VOLTAGE_BASE_RMS, 20);
                near(rms[ch + 3], 0.8 * MODEL_CURRENT_BASE_RMS, 0.2);
            }
        }
        prediction_result_t result;
        uint64_t before = g_processing_snapshot.classifier_calls;
        assert(processing_evaluate_window(&w, &result));
        assert(isfinite(result.distance));
        assert(result.state == PREDICTION_NON_ANOMALOUS || result.state == PREDICTION_CLASSIFIED);
        assert(g_processing_snapshot.classifier_calls == before + (result.state == PREDICTION_CLASSIFIED));
        printf("Prototype fixture %s: D=%.3f gate=%s class=%s (not accuracy acceptance)\n",
               names[mode], result.distance,
               result.state == PREDICTION_CLASSIFIED ? "ANOMALY" : "NO_ANOMALY",
               result.state == PREDICTION_CLASSIFIED ? model_class_name(result.class_index) : "-");
    }
    puts("PASS: four quantized prototype scenarios, fixed scaling, finite gated decisions");
}

int main(void) {
    test_window();
    test_feature_draft();
    test_gate();
    test_validity();
    test_prototype_waveforms();
    puts("HOST TESTS PASS; no target scheduling, LCD or training-parity acceptance implied.");
    return 0;
}
