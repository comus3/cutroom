/* util: small things every module needs (messages, paths, files, numbers). */
#ifndef CR_UTIL_H
#define CR_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define CR_PATH 4096
#define CR_ERR 512

/* Records a reason; the expression is false. */
#define CR_FAIL(err, ...) ((void)snprintf((err), CR_ERR, __VA_ARGS__), false)

/* dir/name into out; false when it does not fit. */
bool cr_join(char out[CR_PATH], const char *dir, const char *name);
/* "~/x" with the home directory; anything else copied. */
void cr_expand(const char *in, char out[CR_PATH]);
/* The absolute form of a path that exists (false when it does not). */
bool cr_absolute(const char *in, char out[CR_PATH]);
/* mkdir -p. */
bool cr_mkdirs(const char *dir);
/* The directory part of a path ("." when there is none). */
void cr_dirname(const char *path, char out[CR_PATH]);
const char *cr_basename(const char *path);
bool cr_exists(const char *path);
/* Size in bytes, or -1. */
int64_t cr_file_size(const char *path);
/* A whole file as a string (to be freed), or NULL with a reason. */
char *cr_read_file(const char *path, size_t *len, char err[CR_ERR]);
/* Written next to the target, then renamed over it. */
bool cr_write_file(const char *path, const void *data, size_t len, char err[CR_ERR]);

/* FNV-1a, 64 bits: names for cache files (not a security hash). */
uint64_t cr_hash(const void *data, size_t len, uint64_t seed);
#define CR_HASH_START UINT64_C(0xcbf29ce484222325)
uint64_t cr_hash_str(const char *s, uint64_t seed);

/* A small, fast, repeatable random source (xoshiro256**): the same seed gives the same edit on
 * every machine. */
struct cr_rng {
    uint64_t s[4];
};
void cr_rng_seed(struct cr_rng *r, uint64_t seed);
uint64_t cr_rng_next(struct cr_rng *r);
/* 0 <= x < 1 */
double cr_rng_unit(struct cr_rng *r);
/* lo <= x < hi */
double cr_rng_range(struct cr_rng *r, double lo, double hi);
/* 0 <= n < count */
size_t cr_rng_index(struct cr_rng *r, size_t count);
/* An index drawn with the given weights (all >= 0, not all zero). */
size_t cr_rng_weighted(struct cr_rng *r, const double *weights, size_t count);

double cr_clamp(double v, double lo, double hi);
/* Monotonic seconds. */
double cr_now(void);

/* Progress for long jobs: a bar on a terminal, "@progress done total" lines when piped (the
 * terminal UI reads those). */
void cr_progress(size_t done, size_t total);
void cr_progress_end(void);

#endif
