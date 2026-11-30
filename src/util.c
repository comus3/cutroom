#include "util.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

bool cr_join(char out[CR_PATH], const char *dir, const char *name)
{
    int w = snprintf(out, CR_PATH, "%s%s%s", dir, dir[0] != '\0' && dir[strlen(dir) - 1] != '/' ? "/" : "", name);
    return w > 0 && w < CR_PATH;
}

void cr_expand(const char *in, char out[CR_PATH])
{
    const char *home = getenv("HOME");
    int w;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0') && home != NULL) {
        w = snprintf(out, CR_PATH, "%s%s", home, in + 1);
    } else {
        w = snprintf(out, CR_PATH, "%s", in);
    }
    if (w < 0 || w >= CR_PATH) {
        out[0] = '\0';
    }
}

bool cr_absolute(const char *in, char out[CR_PATH])
{
    char expanded[CR_PATH];
    char resolved[PATH_MAX];
    cr_expand(in, expanded);
    if (realpath(expanded, resolved) == NULL) {
        return false;
    }
    int w = snprintf(out, CR_PATH, "%s", resolved);
    return w > 0 && w < CR_PATH;
}

bool cr_mkdirs(const char *dir)
{
    char path[CR_PATH];
    int w = snprintf(path, sizeof path, "%s", dir);
    if (w <= 0 || (size_t)w >= sizeof path) {
        return false;
    }
    for (char *p = path + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(path, 0755) != 0 && errno != EEXIST) {
                return false;
            }
            *p = '/';
        }
    }
    return mkdir(path, 0755) == 0 || errno == EEXIST;
}

void cr_dirname(const char *path, char out[CR_PATH])
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL) {
        (void)snprintf(out, CR_PATH, ".");
    } else if (slash == path) {
        (void)snprintf(out, CR_PATH, "/");
    } else {
        (void)snprintf(out, CR_PATH, "%.*s", (int)(slash - path), path);
    }
}

const char *cr_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash != NULL ? slash + 1 : path;
}

bool cr_exists(const char *path)
{
    return access(path, F_OK) == 0;
}

int64_t cr_file_size(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (int64_t)st.st_size : -1;
}

char *cr_read_file(const char *path, size_t *len, char err[CR_ERR])
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        (void)CR_FAIL(err, "%.300s: %s", path, strerror(errno));
        return NULL;
    }
    size_t cap = 1 << 16;
    size_t n = 0;
    char *data = malloc(cap + 1);
    while (data != NULL) {
        n += fread(data + n, 1, cap - n, f);
        if (n < cap) {
            break;
        }
        cap *= 2;
        char *bigger = realloc(data, cap + 1);
        if (bigger == NULL) {
            free(data);
        }
        data = bigger;
    }
    bool bad = data == NULL || ferror(f) != 0;
    (void)fclose(f);
    if (bad) {
        free(data);
        (void)CR_FAIL(err, "%.300s: cannot read", path);
        return NULL;
    }
    data[n] = '\0';
    if (len != NULL) {
        *len = n;
    }
    return data;
}

bool cr_write_file(const char *path, const void *data, size_t len, char err[CR_ERR])
{
    char tmp[CR_PATH + 8];
    int w = snprintf(tmp, sizeof tmp, "%s.part", path);
    if (w <= 0 || (size_t)w >= sizeof tmp) {
        return CR_FAIL(err, "path too long");
    }
    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        return CR_FAIL(err, "%.300s: %s", tmp, strerror(errno));
    }
    bool ok = fwrite(data, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return CR_FAIL(err, "%.300s: %s", path, strerror(errno));
    }
    return true;
}

uint64_t cr_hash(const void *data, size_t len, uint64_t seed)
{
    const unsigned char *p = data;
    uint64_t h = seed;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

uint64_t cr_hash_str(const char *s, uint64_t seed)
{
    return cr_hash(s, strlen(s) + 1, seed);
}

static uint64_t rotl(uint64_t x, int k)
{
    return (x << k) | (x >> (64 - k));
}

void cr_rng_seed(struct cr_rng *r, uint64_t seed)
{
    /* splitmix64 fills the state, as the generator's authors recommend */
    for (int i = 0; i < 4; i++) {
        seed += UINT64_C(0x9e3779b97f4a7c15);
        uint64_t z = seed;
        z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
        r->s[i] = z ^ (z >> 31);
    }
}

uint64_t cr_rng_next(struct cr_rng *r)
{
    uint64_t result = rotl(r->s[1] * 5, 7) * 9;
    uint64_t t = r->s[1] << 17;
    r->s[2] ^= r->s[0];
    r->s[3] ^= r->s[1];
    r->s[1] ^= r->s[2];
    r->s[0] ^= r->s[3];
    r->s[2] ^= t;
    r->s[3] = rotl(r->s[3], 45);
    return result;
}

double cr_rng_unit(struct cr_rng *r)
{
    return (double)(cr_rng_next(r) >> 11) * (1.0 / 9007199254740992.0);
}

double cr_rng_range(struct cr_rng *r, double lo, double hi)
{
    return lo + (hi - lo) * cr_rng_unit(r);
}

size_t cr_rng_index(struct cr_rng *r, size_t count)
{
    size_t i = (size_t)(cr_rng_unit(r) * (double)count);
    return i < count ? i : count - 1;
}

size_t cr_rng_weighted(struct cr_rng *r, const double *weights, size_t count)
{
    double total = 0.0;
    for (size_t i = 0; i < count; i++) {
        total += weights[i] > 0.0 ? weights[i] : 0.0;
    }
    double x = cr_rng_unit(r) * total;
    size_t last = 0;
    for (size_t i = 0; i < count; i++) {
        double w = weights[i] > 0.0 ? weights[i] : 0.0;
        if (w > 0.0) {
            last = i;
            if (x < w) {
                return i;
            }
            x -= w;
        }
    }
    return last;
}

double cr_clamp(double v, double lo, double hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

double cr_now(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static double progress_last;
static bool progress_shown;

void cr_progress(size_t done, size_t total)
{
    double now = cr_now();
    if (done < total && now - progress_last < 0.2) {
        return;
    }
    progress_last = now;
    if (isatty(STDERR_FILENO) == 0) {
        (void)fprintf(stderr, "@progress %zu %zu\n", done, total);
        (void)fflush(stderr);
        return;
    }
    char bar[41];
    size_t fill = total > 0 ? done * 40 / total : 0;
    for (size_t i = 0; i < 40; i++) {
        bar[i] = i < fill ? '#' : '.';
    }
    bar[40] = '\0';
    (void)fprintf(stderr, "\r  [%s] %zu/%zu ", bar, done, total);
    (void)fflush(stderr);
    progress_shown = true;
}

void cr_progress_end(void)
{
    if (progress_shown) {
        (void)fputc('\n', stderr);
        progress_shown = false;
    }
    progress_last = 0.0;
}
