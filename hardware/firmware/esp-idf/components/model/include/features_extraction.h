#ifndef FEATURES_EXTRACTION_H
#define FEATURES_EXTRACTION_H

#include <stdbool.h>
#include <stddef.h>

#define MODEL_CHANNELS 6
#define MODEL_FEATURES 21


bool processing_features(const float samples[][MODEL_CHANNELS], size_t count,
                         double sample_rate_hz, double fundamental_hz,
                         double features[MODEL_FEATURES]);

#endif
