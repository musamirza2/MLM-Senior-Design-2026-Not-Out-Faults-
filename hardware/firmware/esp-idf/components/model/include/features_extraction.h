#ifndef FEATURES_EXTRACTION_H
#define FEATURES_EXTRACTION_H

#include <stdbool.h>
#include <stddef.h>

#define MODEL_CHANNELS 6
#define MODEL_FEATURES 21

/* Chronological Va,Vb,Vc,Ia,Ib,Ic samples; no UART or ring-buffer dependency.
 * This repairs the existing least-squares fundamental-RMS draft. Its negative
 * exponent convention and formulas still require training-reference approval.
 * This is NOT an approved replacement for the missing Stage4 CSV generator. */
bool processing_features(const float samples[][MODEL_CHANNELS], size_t count,
                         double sample_rate_hz, double fundamental_hz,
                         double features[MODEL_FEATURES]);

#endif
