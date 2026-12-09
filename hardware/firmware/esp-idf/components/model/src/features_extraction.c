//Headers
#include "feature_extraction.h"
#include <math.h>
#include <complex.h>
#include <stdio.h>
#include <stdbool.h>
#include <float.h>

#define FEATURE_COUNT 21
#define PI 3.14159265358979323846
#define FREQ 60.0

//Safe Ratio Func (prevents division by 0, )
double safe_ratio(double num, double den) {
    const double EPS = 1e-12;

    if (fabs(den) <= EPS) {
        return 0.0;
    }

    return num / den;
}

//Fundamental Phasor (converts waveform into phasor)
double complex fundamental_phasor(const double *x, int length,
                                int samples_per_cycle) {

    int n_complete = (length / samples_per_cycle) * samples_per_cycle;

    if (n_complete == 0) {
        return 0.0 + 0.0 * I;
    }

    double complex sum = 0.0 + 0.0 * I;

    for (int n = 0; n < n_complete; n++) {
        double angle = (2.0 * M_PI * n) / samples_per_cycle;

        sum += x[n] * cexp(I * angle);
    }

    return sqrt(2.0) * sum / n_complete;
}


//Sequence Components (Computes from 3 phase phasors)
void sequence_components(double complex a_phase, double complex b_phase,
                        double complex c_phase, double complex *zero,
                        double complex *positive, double complex *negative) {

    double complex alpha = cexp(I * 2.0 * M_PI / 3.0);

    *zero = (a_phase + b_phase +c_phase) / 3.0;

    *positive = (a_phase + alpha * b_phase + alpha * alpha * c_phase) / 3.0;

    *negative = (a_phase + alpha * alpha * b_phase + alpha * c_phase)/ 3.0;
}

//Component Ratio Feature (Given 1 window of samples, computes the ratio of 4 outputs that are used for Mahalanobis anomally detection)
void extract_component_ratio_features(
    const Window *window,
    int samples_per_cycle,
    ComponentRatioFeatures *features) {
    double complex ia_ph = fundamental_phasor(window->IA, 16, samples_per_cycle);

    double complex ib_ph = fundamental_phasor(window->IB, 16, samples_per_cycle);

    double complex ic_ph = fundamental_phasor(window->IC, 16, samples_per_cycle);

    double complex va_ph = fundamental_phasor(window->VA, 16, samples_per_cycle);

    double complex vb_ph = fundamental_phasor(window->VB, 16, samples_per_cycle);

    double complex vc_ph = fundamental_phasor(window->VC, 16, samples_per_cycle);

    double complex i0;
    double complex i1;
    double complex i2;

    double complex v0;
    double complex v1;
    double complex v2;

    sequence_components(ia_ph,
                        ib_ph,
                        ic_ph,
                        &i0,
                        &i1,
                        &i2
    );
    sequence_components(va_ph,
                        vb_ph,
                        vc_ph,
                        &v0,
                        &v1,
                        &v2
    );

    features->I0_I1 = safe_ratio(cabs(i0), cabs(i1));

    features->I2_I1 = safe_ratio(cabs(i2), cabs(i1));

    features->V0_V1 = safe_ratio(cabs(v0), cabs(v1));

    features->V2_V1 = safe_ratio(cabs(v2), cabs(v1));
}




static bool fit_fundamental(const SampleWindow_t *window, 
                            double sample_rate_hr, 
                            double complex phasor[NUM_CHANNELS]) {
    // Period =  2 * pi / T  
    const double step = 2 * PI * FREQ / sample_rate_hr;
    const double n = WINDOW_SIZE;
    double c_sum = 0.0, s_sum = 0.0;
    double cc_sum = 0.0, ss_sum = 0.0, cs_sum = 0.0;
    double x_sum[NUM_CHANNELS] = {0};
    double xc_sum[NUM_CHANNELS] = {0};
    double xs_sum[NUM_CHANNELS] = {0};
    for (unsigned k = 0; k < WINDOW_SIZE; ++k) {
        const float *sample = window->samples[(window->head + k) % WINDOW_SIZE];
        const double c = cos(step * k);
        const double s = sin(step * k);

        c_sum += c;
        s_sum += s;
        cc_sum += c * c;
        ss_sum += s * s;
        cs_sum += c * s;

        for (unsigned ch = 0; ch < NUM_CHANNELS; ++ch) {
            const double x = sample[ch];
            x_sum[ch] += x;
            xc_sum[ch] += x * c;
            xs_sum[ch] += x * s;
        }
    }
    // Center the basis functions to account for the fitted DC term.
    const double cc = cc_sum - c_sum * c_sum / n;
    const double ss = ss_sum - s_sum * s_sum / n;
    const double cs = cs_sum - c_sum * s_sum / n;
    const double det = cc * ss - cs * cs;
    if (!(det > 0.0)) {
        return false;
        for (unsigned ch = 0; ch < NUM_CHANNELS; ++ch) {
            const double xc = xc_sum[ch] - x_sum[ch] * c_sum / n;
            const double xs = xs_sum[ch] - x_sum[ch] * s_sum / n;
            const double cosine = (ss * xc - cs * xs) / det;
            const double sine = (cc * xs - cs * xc) / det;
            phasor[ch] = (cosine - I * sine) / sqrt(2.0);
        }
        return true;
    }
}