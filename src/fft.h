/* fft: a plain radix-2 Fourier transform and what the tools build on it. Pure. */
#ifndef CR_FFT_H
#define CR_FFT_H

#include <stdbool.h>
#include <stddef.h>

/* In place, n a power of two (1 <= n). inverse includes the 1/n. */
void cr_fft(double *re, double *im, size_t n, bool inverse);
size_t cr_pow2_at_least(size_t n);

/* Autocorrelation of x (its mean removed first) for lags 0..n-1, not normalised.
 * false when out of memory. */
bool cr_autocorr(const double *x, size_t n, double *out);

/* Normalised cross-correlation of a short signal a (length n) against every offset of a long
 * one b (length m >= n): out[k] for k = 0..m-n is the correlation coefficient of a with
 * b[k..k+n). false when out of memory or m < n. */
bool cr_ncc(const float *a, size_t n, const float *b, size_t m, double *out);

#endif
