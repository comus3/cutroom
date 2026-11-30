#include "fft.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.14159265358979323846

size_t cr_pow2_at_least(size_t n)
{
    size_t p = 1;
    while (p < n) {
        p <<= 1;
    }
    return p;
}

void cr_fft(double *re, double *im, size_t n, bool inverse)
{
    /* bit reversal */
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; (j & bit) != 0; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            double t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    /* the n/2 rotations, computed once per size (the tools use two or three sizes) */
    static double *table_re;
    static double *table_im;
    static size_t table_n;
    if (table_n != n) {
        free(table_re);
        free(table_im);
        table_re = malloc((n / 2 + 1) * sizeof *table_re);
        table_im = malloc((n / 2 + 1) * sizeof *table_im);
        table_n = table_re != NULL && table_im != NULL ? n : 0;
        for (size_t k = 0; table_n != 0 && k < n / 2; k++) {
            double angle = -2.0 * PI * (double)k / (double)n;
            table_re[k] = cos(angle);
            table_im[k] = sin(angle);
        }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        size_t stride = n / len;
        for (size_t i = 0; i < n; i += len) {
            for (size_t k = 0; k < len / 2; k++) {
                double cr;
                double ci;
                if (table_n != 0) {
                    cr = table_re[k * stride];
                    ci = inverse ? -table_im[k * stride] : table_im[k * stride];
                } else { /* no memory for the table: slower, same result */
                    double angle = 2.0 * PI * (double)k / (double)len * (inverse ? 1.0 : -1.0);
                    cr = cos(angle);
                    ci = sin(angle);
                }
                size_t a = i + k;
                size_t b = a + len / 2;
                double xr = re[b] * cr - im[b] * ci;
                double xi = re[b] * ci + im[b] * cr;
                re[b] = re[a] - xr;
                im[b] = im[a] - xi;
                re[a] += xr;
                im[a] += xi;
            }
        }
    }
    if (inverse) {
        for (size_t i = 0; i < n; i++) {
            re[i] /= (double)n;
            im[i] /= (double)n;
        }
    }
}

bool cr_autocorr(const double *x, size_t n, double *out)
{
    size_t len = cr_pow2_at_least(2 * n);
    double *re = calloc(len, sizeof *re);
    double *im = calloc(len, sizeof *im);
    if (re == NULL || im == NULL || n == 0) {
        free(re);
        free(im);
        return false;
    }
    double mean = 0.0;
    for (size_t i = 0; i < n; i++) {
        mean += x[i];
    }
    mean /= (double)n;
    for (size_t i = 0; i < n; i++) {
        re[i] = x[i] - mean;
    }
    cr_fft(re, im, len, false);
    for (size_t i = 0; i < len; i++) {
        re[i] = re[i] * re[i] + im[i] * im[i];
        im[i] = 0.0;
    }
    cr_fft(re, im, len, true);
    memcpy(out, re, n * sizeof *out);
    free(re);
    free(im);
    return true;
}

bool cr_ncc(const float *a, size_t n, const float *b, size_t m, double *out)
{
    if (n == 0 || m < n) {
        return false;
    }
    size_t len = cr_pow2_at_least(m + n);
    double *ar = calloc(len, sizeof *ar);
    double *ai = calloc(len, sizeof *ai);
    double *br = calloc(len, sizeof *br);
    double *bi = calloc(len, sizeof *bi);
    if (ar == NULL || ai == NULL || br == NULL || bi == NULL) {
        free(ar);
        free(ai);
        free(br);
        free(bi);
        return false;
    }
    double mean = 0.0;
    double var = 0.0;
    for (size_t i = 0; i < n; i++) {
        mean += (double)a[i];
    }
    mean /= (double)n;
    for (size_t i = 0; i < n; i++) {
        double d = (double)a[i] - mean;
        var += d * d;
    }
    double sd = sqrt(var / (double)n) + 1e-9;
    for (size_t i = 0; i < n; i++) {
        ar[i] = ((double)a[i] - mean) / sd;
    }
    for (size_t i = 0; i < m; i++) {
        br[i] = (double)b[i];
    }
    cr_fft(ar, ai, len, false);
    cr_fft(br, bi, len, false);
    /* correlation: conj(A) * B */
    for (size_t i = 0; i < len; i++) {
        double r = ar[i] * br[i] + ai[i] * bi[i];
        double im = ar[i] * bi[i] - ai[i] * br[i];
        ar[i] = r;
        ai[i] = im;
    }
    cr_fft(ar, ai, len, true);
    /* the window's own mean and spread at every offset, from running sums */
    double s = 0.0;
    double s2 = 0.0;
    for (size_t i = 0; i < n; i++) {
        s += (double)b[i];
        s2 += (double)b[i] * (double)b[i];
    }
    for (size_t k = 0; k + n <= m; k++) {
        double mu = s / (double)n;
        double v = s2 / (double)n - mu * mu;
        double bsd = sqrt(v > 1e-12 ? v : 1e-12);
        /* a is zero-mean, so the window's mean drops out of the product */
        out[k] = ar[k] / ((double)n * bsd);
        if (k + n < m) {
            double gone = (double)b[k];
            double come = (double)b[k + n];
            s += come - gone;
            s2 += come * come - gone * gone;
        }
    }
    free(ar);
    free(ai);
    free(br);
    free(bi);
    return true;
}
