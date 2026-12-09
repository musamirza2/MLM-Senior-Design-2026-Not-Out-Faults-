//Headers
#include <math.h>
#include <complex.h>

#define WINDOW_SAMPLES 16  // Match your window buffer length / samples_per_cycle

typedef struct {
    double VA[WINDOW_SAMPLES];
    double VB[WINDOW_SAMPLES];
    double VC[WINDOW_SAMPLES];
    double IA[WINDOW_SAMPLES];
    double IB[WINDOW_SAMPLES];
    double IC[WINDOW_SAMPLES];
    int length;
} Window;

typedef struct {
    double I0_I1;
    double I2_I1;
    double V0_V1;
    double V2_V1;
} ComponentRatioFeatures;


//Safe Ratio Func (prevents division by 0, )
double safe_ratio(double num,
                  double den);

//Fundamental Phasor (converts waveform into phasor)
double complex fundamental_phasor(const double *x,
                                    int length,
                                    int samples_per_cycle);


//Sequence Components (Computes from 3 phase phasors)
void sequence_components(
    double complex a_phase,
    double complex b_phase,
    double complex c_phase,
    double complex *zero,
    double complex *positive,
    double complex *negative);

//Component Ratio Feature (Given 1 window of samples, computes the ratio of 4 outputs that are used for Mahalanobis anomally detection)
void extract_component_ratio_features(
    const Window *window,
    int samples_per_cycle,
    ComponentRatioFeatures *features);