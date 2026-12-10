#include "mahalanobis_model.h"
#include <complex.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>

#define PI 3.14159265358979323846
#define EPSILON 1e-12
#define RATIO_THRESHOLD 3.883288760853076

static const double ratio_mean[4] = {
    0.008444729392038800,
    0.053903633807777800,
    0.000544052129766523,
    0.020778521575550580,
};

static const double ratio_inv_cov[4][4] = {
    {
        1025185.2540906866,
        8354.160542185415,
        -493550.5958120894,
        -72766.2579287078,
    },
    {
        8354.160542185886,
        1339.8976692774986,
        124580.19644739086,
        -3501.608339541716,
    },
    {
        -493550.5958124586,
        124580.1964473891,
        167856771.68946686,
        -581618.7777911102,
    },
    {
        -72766.25792870816,
        -3501.6083395416867,
        -581618.777791134,
        13152.282928910823,
    },
};

static double safe_ratio(double numerator, double denominator)
{
    return fabs(denominator) > EPSILON
        ? numerator / denominator
        : 0.0;
}

static double complex phasor(
    const float samples[RATIO_WINDOW_SAMPLES][6],
    int channel)
{
    double complex sum = 0.0 + 0.0 * I;

    for (int n = 0; n < RATIO_WINDOW_SAMPLES; ++n) {
        double angle = 2.0 * PI * n / RATIO_WINDOW_SAMPLES;
        /* Prototype ABC convention matches the feature extractor and sender.
         * Original notebook used +j; parameters need future revalidation. */
        sum += (double)samples[n][channel] * cexp(-I * angle);
    }

    return sqrt(2.0) * sum / RATIO_WINDOW_SAMPLES;
}

static void sequence_components(
    double complex a,
    double complex b,
    double complex c,
    double complex *zero,
    double complex *positive,
    double complex *negative)
{
    double complex alpha = cexp(I * 2.0 * PI / 3.0);

    *zero = (a + b + c) / 3.0;
    *positive = (a + alpha * b + alpha * alpha * c) / 3.0;
    *negative = (a + alpha * alpha * b + alpha * c) / 3.0;
}

bool ratio_model_score(
    const float samples[RATIO_WINDOW_SAMPLES][6],
    double *distance,
    bool *anomaly)
{
    if (samples == NULL || distance == NULL || anomaly == NULL) {
        return false;
    }

    *distance = NAN;
    *anomaly = false;
    for (unsigned n = 0; n < RATIO_WINDOW_SAMPLES; ++n) {
        for (unsigned channel = 0; channel < 6; ++channel) {
            if (!isfinite(samples[n][channel])) return false;
        }
    }

    double complex ia = phasor(samples, 3);
    double complex ib = phasor(samples, 4);
    double complex ic = phasor(samples, 5);

    double complex va = phasor(samples, 0);
    double complex vb = phasor(samples, 1);
    double complex vc = phasor(samples, 2);

    double complex i0, i1, i2;
    double complex v0, v1, v2;

    sequence_components(ia, ib, ic, &i0, &i1, &i2);
    sequence_components(va, vb, vc, &v0, &v1, &v2);

    double features[4] = {
        safe_ratio(cabs(i0), cabs(i1)),
        safe_ratio(cabs(i2), cabs(i1)),
        safe_ratio(cabs(v0), cabs(v1)),
        safe_ratio(cabs(v2), cabs(v1)),
    };

    double diff[4];

    for (int i = 0; i < 4; ++i) {
        if (!isfinite(features[i])) {
            return false;
        }

        diff[i] = features[i] - ratio_mean[i];
    }

    double squared_distance = 0.0;

    for (int row = 0; row < 4; ++row) {
        double product = 0.0;

        for (int col = 0; col < 4; ++col) {
            product += ratio_inv_cov[row][col] * diff[col];
        }

        squared_distance += diff[row] * product;
    }

    if (!isfinite(squared_distance)) {
        return false;
    }

    if (squared_distance < 0.0) {
        squared_distance = 0.0;
    }

    *distance = sqrt(squared_distance);
    *anomaly = *distance > RATIO_THRESHOLD;

    return isfinite(*distance);
}
