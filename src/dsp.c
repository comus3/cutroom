#include "dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fft.h"

#define PI 3.14159265358979323846

/* Slaney's mel scale: linear below 1 kHz, logarithmic above. */
static double hz_to_mel(double hz)
{
    const double f_sp = 200.0 / 3.0;
    const double min_log_hz = 1000.0;
    const double min_log_mel = min_log_hz / f_sp;
    const double logstep = log(6.4) / 27.0;
    return hz >= min_log_hz ? min_log_mel + log(hz / min_log_hz) / logstep : hz / f_sp;
}

static double mel_to_hz(double mel)
{
    const double f_sp = 200.0 / 3.0;
    const double min_log_hz = 1000.0;
    const double min_log_mel = min_log_hz / f_sp;
    const double logstep = log(6.4) / 27.0;
    return mel >= min_log_mel ? min_log_hz * exp(logstep * (mel - min_log_mel)) : f_sp * mel;
}

/* Sample i of the signal extended by mirroring at both ends (the end samples are not doubled). */
static float mirrored(const float *y, size_t n, long i)
{
    long last = (long)n - 1;
    if (last <= 0) {
        return n == 1 ? y[0] : 0.0f;
    }
    while (i < 0 || i > last) {
        i = i < 0 ? -i : 2 * last - i;
    }
    return y[i];
}

bool cr_mel(const float *y, size_t n, double rate, size_t n_fft, size_t hop, size_t bands, double fmin,
            double fmax, struct cr_mel *out)
{
    size_t bins = n_fft / 2 + 1;
    size_t frames = 1 + n / hop;
    out->v = calloc(bands * frames, sizeof *out->v);
    out->bands = bands;
    out->frames = frames;
    double *window = malloc(n_fft * sizeof *window);
    double *re = malloc(n_fft * sizeof *re);
    double *im = malloc(n_fft * sizeof *im);
    double *power = malloc(bins * sizeof *power);
    double *edges = malloc((bands + 2) * sizeof *edges);
    if (out->v == NULL || window == NULL || re == NULL || im == NULL || power == NULL || edges == NULL) {
        free(window);
        free(re);
        free(im);
        free(power);
        free(edges);
        cr_mel_free(out);
        return false;
    }
    for (size_t i = 0; i < n_fft; i++) {
        window[i] = 0.5 - 0.5 * cos(2.0 * PI * (double)i / (double)n_fft);
    }
    double mel_lo = hz_to_mel(fmin);
    double mel_hi = hz_to_mel(fmax);
    for (size_t b = 0; b < bands + 2; b++) {
        edges[b] = mel_to_hz(mel_lo + (mel_hi - mel_lo) * (double)b / (double)(bands + 1));
    }
    double bin_hz = rate / (double)n_fft;
    for (size_t f = 0; f < frames; f++) {
        long start = (long)(f * hop) - (long)(n_fft / 2);
        for (size_t i = 0; i < n_fft; i++) {
            re[i] = (double)mirrored(y, n, start + (long)i) * window[i];
            im[i] = 0.0;
        }
        cr_fft(re, im, n_fft, false);
        for (size_t k = 0; k < bins; k++) {
            power[k] = re[k] * re[k] + im[k] * im[k];
        }
        /* triangular bands, each scaled so its area is the same (Slaney's normalisation) */
        for (size_t b = 0; b < bands; b++) {
            double lo = edges[b];
            double mid = edges[b + 1];
            double hi = edges[b + 2];
            double norm = 2.0 / (hi - lo);
            size_t k0 = (size_t)ceil(lo / bin_hz);
            double sum = 0.0;
            for (size_t k = k0; k < bins && (double)k * bin_hz < hi; k++) {
                double hz = (double)k * bin_hz;
                double w = hz <= mid ? (hz - lo) / (mid - lo) : (hi - hz) / (hi - mid);
                if (w > 0.0) {
                    sum += w * power[k];
                }
            }
            out->v[b * frames + f] = (float)(sum * norm);
        }
    }
    free(window);
    free(re);
    free(im);
    free(power);
    free(edges);
    return true;
}

void cr_mel_free(struct cr_mel *m)
{
    free(m->v);
    m->v = NULL;
    m->bands = m->frames = 0;
}

double *cr_onset_strength(const struct cr_mel *power, size_t n_fft, size_t hop)
{
    size_t frames = power->frames;
    size_t total = power->bands * frames;
    double *env = calloc(frames > 0 ? frames : 1, sizeof *env);
    float *db = malloc((total > 0 ? total : 1) * sizeof *db);
    if (env == NULL || db == NULL) {
        free(env);
        free(db);
        return NULL;
    }
    /* decibels, with nothing more than 80 dB under the loudest value */
    float top = -1e30f;
    for (size_t i = 0; i < total; i++) {
        double p = (double)power->v[i];
        db[i] = (float)(10.0 * log10(p > 1e-10 ? p : 1e-10));
        top = db[i] > top ? db[i] : top;
    }
    for (size_t i = 0; i < total; i++) {
        db[i] = db[i] < top - 80.0f ? top - 80.0f : db[i];
    }
    size_t shift = n_fft / (2 * hop) + 1;
    for (size_t f = 1; f < frames; f++) {
        double sum = 0.0;
        for (size_t b = 0; b < power->bands; b++) {
            double d = (double)db[b * frames + f] - (double)db[b * frames + f - 1];
            sum += d > 0.0 ? d : 0.0;
        }
        if (f - 1 + shift < frames) {
            env[f - 1 + shift] = sum / (double)power->bands;
        }
    }
    free(db);
    return env;
}

double *cr_rms(const float *y, size_t n, size_t n_fft, size_t hop, size_t *frames)
{
    size_t count = 1 + n / hop;
    double *out = calloc(count, sizeof *out);
    if (out == NULL) {
        return NULL;
    }
    for (size_t f = 0; f < count; f++) {
        long start = (long)(f * hop) - (long)(n_fft / 2);
        double sum = 0.0;
        for (size_t i = 0; i < n_fft; i++) {
            long k = start + (long)i;
            if (k >= 0 && (size_t)k < n) {
                sum += (double)y[k] * (double)y[k];
            }
        }
        out[f] = sqrt(sum / (double)n_fft);
    }
    *frames = count;
    return out;
}

static int by_value(const void *a, const void *b)
{
    double x = *(const double *)a;
    double y = *(const double *)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

double cr_percentile(const double *v, size_t n, double q)
{
    if (n == 0) {
        return 0.0;
    }
    double *sorted = malloc(n * sizeof *sorted);
    if (sorted == NULL) {
        return v[0];
    }
    memcpy(sorted, v, n * sizeof *sorted);
    qsort(sorted, n, sizeof *sorted, by_value);
    double rank = q / 100.0 * (double)(n - 1);
    rank = rank < 0.0 ? 0.0 : rank > (double)(n - 1) ? (double)(n - 1) : rank;
    size_t lo = (size_t)rank;
    size_t hi = lo + 1 < n ? lo + 1 : lo;
    double out = sorted[lo] + (sorted[hi] - sorted[lo]) * (rank - (double)lo);
    free(sorted);
    return out;
}

double cr_median(const double *v, size_t n)
{
    return cr_percentile(v, n, 50.0);
}

double cr_sample(const double *v, size_t n, double index)
{
    if (n == 0) {
        return 0.0;
    }
    if (index <= 0.0) {
        return v[0];
    }
    if (index >= (double)(n - 1)) {
        return v[n - 1];
    }
    size_t i = (size_t)index;
    return v[i] + (v[i + 1] - v[i]) * (index - (double)i);
}

bool cr_line_fit(const double *x, const double *y, size_t n, double *slope, double *intercept)
{
    double sx = 0.0;
    double sy = 0.0;
    double sxx = 0.0;
    double sxy = 0.0;
    for (size_t i = 0; i < n; i++) {
        sx += x[i];
        sy += y[i];
        sxx += x[i] * x[i];
        sxy += x[i] * y[i];
    }
    double den = (double)n * sxx - sx * sx;
    if (n < 2 || fabs(den) < 1e-12) {
        return false;
    }
    *slope = ((double)n * sxy - sx * sy) / den;
    *intercept = (sy - *slope * sx) / (double)n;
    return true;
}

void cr_gauss(float *row, size_t n, double sigma)
{
    int radius = (int)(4.0 * sigma + 0.5);
    if (n == 0 || radius <= 0 || radius > 64) {
        return;
    }
    double kernel[129];
    double sum = 0.0;
    for (int k = -radius; k <= radius; k++) {
        kernel[k + radius] = exp(-0.5 * (double)(k * k) / (sigma * sigma));
        sum += kernel[k + radius];
    }
    float *copy = malloc(n * sizeof *copy);
    if (copy == NULL) {
        return;
    }
    memcpy(copy, row, n * sizeof *copy);
    for (size_t i = 0; i < n; i++) {
        double acc = 0.0;
        for (int k = -radius; k <= radius; k++) {
            long j = (long)i + k;
            /* mirror with the edge sample doubled, as scipy's "reflect" does */
            while (j < 0 || j >= (long)n) {
                j = j < 0 ? -j - 1 : 2 * (long)n - 1 - j;
            }
            acc += kernel[k + radius] * (double)copy[j];
        }
        row[i] = (float)(acc / sum);
    }
    free(copy);
}
