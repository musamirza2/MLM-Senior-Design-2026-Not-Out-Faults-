#ifndef RATIO_MAHALANOBIS_H
#define RATIO_MAHALANOBIS_H

#include <stdbool.h>

#define RATIO_WINDOW_SAMPLES 16

bool ratio_model_score(
    const float samples[RATIO_WINDOW_SAMPLES][6],
    double *distance,
    bool *anomaly);

#endif