/* dsp: the audio measurements the tools share (mel spectra, onset strength, loudness) and small
 * statistics. Pure. */
#ifndef CR_DSP_H
#define CR_DSP_H

#include <stdbool.h>
#include <stddef.h>

/* A mel spectrogram: bands x frames power values, band after band. */
struct cr_mel {
    float *v; /* v[band * frames + frame] */
    size_t bands;
    size_t frames;
};

/* Power mel spectrogram of a mono signal: Hann window of n_fft, frames every hop samples,
 * centred (the signal is mirrored at both ends), Slaney mel bands from fmin to fmax.
 * frames = 1 + n / hop. false when out of memory. */
bool cr_mel(const float *y, size_t n, double rate, size_t n_fft, size_t hop, size_t bands, double fmin,
            double fmax, struct cr_mel *out);
void cr_mel_free(struct cr_mel *m);

/* Onset strength per frame: how much louder (in dB, per mel band, averaged) each frame is than
 * the one before; never negative. One value per frame of the mel spectrogram it is given, with
 * the delay of the analysis window compensated (shift = n_fft / (2 hop) + 1 frames). */
double *cr_onset_strength(const struct cr_mel *power, size_t n_fft, size_t hop);

/* Root-mean-square level per frame (frame of n_fft samples around every hop). frames = 1 + n / hop. */
double *cr_rms(const float *y, size_t n, size_t n_fft, size_t hop, size_t *frames);

/* The q-th percentile (0..100) with linear interpolation between ranks. v is not changed. */
double cr_percentile(const double *v, size_t n, double q);
double cr_median(const double *v, size_t n);
/* Value of a sampled curve at a fractional index (clamped to its ends). */
double cr_sample(const double *v, size_t n, double index);
/* Least-squares line y = slope x + intercept. false with fewer than two different x. */
bool cr_line_fit(const double *x, const double *y, size_t n, double *slope, double *intercept);
/* Gaussian smoothing along a row, in place (edges mirrored). */
void cr_gauss(float *row, size_t n, double sigma);

#endif
