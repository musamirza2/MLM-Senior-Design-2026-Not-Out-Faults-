#include "features_extraction.h"

#include <complex.h>
#include <float.h>
#include <math.h>

#define PI 3.14159265358979323846

static bool fit_fundamental(const float samples[][MODEL_CHANNELS], size_t count,
                            double sample_rate_hz, double fundamental_hz,
                            double complex phasor[MODEL_CHANNELS]) {
    const double step = 2.0 * PI * fundamental_hz / sample_rate_hz;
    const double n = (double)count;
    double c_sum = 0.0, s_sum = 0.0;
    double cc_sum = 0.0, ss_sum = 0.0, cs_sum = 0.0;
    double x_sum[MODEL_CHANNELS] = {0};
    double xc_sum[MODEL_CHANNELS] = {0};
    double xs_sum[MODEL_CHANNELS] = {0};

    for (size_t k = 0; k < count; ++k) {
        const double c = cos(step * k);
        const double s = sin(step * k);
        c_sum += c;
        s_sum += s;
        cc_sum += c * c;
        ss_sum += s * s;
        cs_sum += c * s;
        for (unsigned ch = 0; ch < MODEL_CHANNELS; ++ch) {
            const double x = samples[k][ch];
            if (!isfinite(x)) return false;
            x_sum[ch] += x;
            xc_sum[ch] += x * c;
            xs_sum[ch] += x * s;
        }
    }

    /* Fit a DC term as well as sine and cosine. */
    const double cc = cc_sum - c_sum * c_sum / n;
    const double ss = ss_sum - s_sum * s_sum / n;
    const double cs = cs_sum - c_sum * s_sum / n;
    const double det = cc * ss - cs * cs;
    if (!isfinite(det) || det <= DBL_EPSILON * n * n) return false;

    for (unsigned ch = 0; ch < MODEL_CHANNELS; ++ch) {
        const double xc = xc_sum[ch] - x_sum[ch] * c_sum / n;
        const double xs = xs_sum[ch] - x_sum[ch] * s_sum / n;
        const double cosine = (ss * xc - cs * xs) / det;
        const double sine = (cc * xs - cs * xc) / det;
        phasor[ch] = (cosine - I * sine) / sqrt(2.0);
    }
    return true;
}

static void sequence_rms(const double complex phase[3], double rms[3]) {
    const double complex alpha = -0.5 + I * (sqrt(3.0) / 2.0);
    const double complex a = phase[0], b = phase[1], c = phase[2];
    rms[0] = cabs((a + b + c) / 3.0);
    rms[1] = cabs((a + alpha * b + conj(alpha) * c) / 3.0);
    rms[2] = cabs((a + conj(alpha) * b + alpha * c) / 3.0);
}

static double imbalance_pct(const double rms[3]) {
    const double high = fmax(rms[0], fmax(rms[1], rms[2]));
    const double low = fmin(rms[0], fmin(rms[1], rms[2]));
    const double mean = (rms[0] + rms[1] + rms[2]) / 3.0;
    return 100.0 * (high - low) / mean;
}

bool processing_features(const float samples[][MODEL_CHANNELS], size_t count,
                         double sample_rate_hz, double fundamental_hz,
                         double features[MODEL_FEATURES]) {
    if (features == NULL) return false;
    for (unsigned j = 0; j < MODEL_FEATURES; ++j) features[j] = NAN;
    if (samples == NULL || count < 3 || !isfinite(sample_rate_hz) ||
        !isfinite(fundamental_hz) || fundamental_hz <= 0.0 ||
        sample_rate_hz <= 2.0 * fundamental_hz) {
        return false;
    }

    double complex phasor[MODEL_CHANNELS];
    if (!fit_fundamental(samples, count, sample_rate_hz, fundamental_hz, phasor)) {
        return false;
    }
    double v[3], i[3], v_seq[3], i_seq[3];
    for (unsigned phase = 0; phase < 3; ++phase) {
        v[phase] = cabs(phasor[phase]);
        i[phase] = cabs(phasor[phase + 3]);
    }
    sequence_rms(phasor, v_seq);
    sequence_rms(phasor + 3, i_seq);

    if (i[0] <= DBL_EPSILON || i[1] <= DBL_EPSILON ||
        i[2] <= DBL_EPSILON || i_seq[1] <= DBL_EPSILON ||
        v_seq[1] <= DBL_EPSILON) {
        return false;
    }

    double out[MODEL_FEATURES] = {
        v[0], v[1], v[2], v_seq[1], v_seq[2], v_seq[0],
        i[0], i[1], i[2], i_seq[1], i_seq[2],
        v[2] / i[2], v[0] / i[0], v[1] / i[1], i_seq[0],
        imbalance_pct(i), imbalance_pct(v),
        i_seq[2] / i_seq[1], i_seq[0] / i_seq[1],
        v_seq[2] / v_seq[1], v_seq[0] / v_seq[1],
    };
    for (unsigned j = 0; j < MODEL_FEATURES; ++j) {
        if (!isfinite(out[j])) return false;
    }
    for (unsigned j = 0; j < MODEL_FEATURES; ++j) features[j] = out[j];
    return true;
}
