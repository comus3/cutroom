#include "clipinfo.h"

#include <jansson.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "dsp.h"
#include "fft.h"
#include "media.h"
#include "proc.h"

#define W 160
#define H 90
#define VIDEO_VERSION 1
#define SYNC_VERSION 1

#define SR 11025
#define HOP 128
#define FPS_A ((double)SR / HOP)
#define BANDS 32
#define WIN 8.0     /* seconds matched at a time */
#define WIN_HOP 2.0
#define R_MIN 0.42  /* window match score needed (noise is about 0.2) */

/* -- picture ------------------------------------------------------------------------------- */

void cr_frame_measures(const unsigned char *grey, const unsigned char *prev, int w, int h, float *bright,
                       float *motion, float *sharp, float thumb[CR_THUMB])
{
    double sum = 0.0;
    double diff = 0.0;
    size_t count = (size_t)w * (size_t)h;
    for (size_t i = 0; i < count; i++) {
        sum += grey[i];
        if (prev != NULL) {
            diff += abs((int)grey[i] - (int)prev[i]);
        }
    }
    *bright = (float)(sum / (double)count / 255.0);
    *motion = (float)(diff / (double)count / 255.0);
    /* Laplacian on the inside of the picture, then its variance */
    double ls = 0.0;
    double ls2 = 0.0;
    size_t inner = 0;
    for (int y = 1; y + 1 < h; y++) {
        for (int x = 1; x + 1 < w; x++) {
            const unsigned char *p = grey + (size_t)y * (size_t)w + (size_t)x;
            double v = (4.0 * p[0] - p[-w] - p[w] - p[-1] - p[1]) / 255.0;
            ls += v;
            ls2 += v * v;
            inner++;
        }
    }
    double mean = inner > 0 ? ls / (double)inner : 0.0;
    *sharp = (float)(inner > 0 ? ls2 / (double)inner - mean * mean : 0.0);
    int th = h / 9;
    int tw = w / 16;
    for (int r = 0; r < 9; r++) {
        for (int c = 0; c < 16; c++) {
            double t = 0.0;
            for (int y = 0; y < th; y++) {
                for (int x = 0; x < tw; x++) {
                    t += grey[(size_t)(r * th + y) * (size_t)w + (size_t)(c * tw + x)];
                }
            }
            thumb[r * 16 + c] = (float)(t / (double)(th * tw) / 255.0);
        }
    }
}

static bool info_alloc(struct cr_clipinfo *info, size_t n)
{
    size_t m = n > 0 ? n : 1;
    info->n = n;
    info->bright = calloc(m, sizeof(float));
    info->motion = calloc(m, sizeof(float));
    info->sharp = calloc(m, sizeof(float));
    info->color = calloc(m * 3, sizeof(float));
    info->thumb = calloc(m * CR_THUMB, sizeof(float));
    return info->bright != NULL && info->motion != NULL && info->sharp != NULL && info->color != NULL &&
           info->thumb != NULL;
}

/* Streams the clip through ffmpeg as small RGB frames: memory stays flat whatever its length. */
static bool measure_video(const char *clip, long duration_ms, struct cr_clipinfo *info, char err[CR_ERR])
{
    size_t cap = (size_t)(duration_ms > 0 ? duration_ms : 0) * CR_CLIP_RATE / 1000 + 64;
    if (!info_alloc(info, cap)) {
        return CR_FAIL(err, "out of memory");
    }
    struct cr_argv a;
    struct cr_child c;
    cr_argv_init(&a);
    cr_argv_adds(&a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", "-threads", "4", "-i", clip, "-an",
                 "-vf", (char *)NULL);
    cr_argv_addf(&a, "fps=%d,scale=%d:%d:flags=area", CR_CLIP_RATE, W, H);
    cr_argv_adds(&a, "-pix_fmt", "rgb24", "-f", "rawvideo", "-", (char *)NULL);
    bool ok = cr_spawn(&a, CR_PIPE_OUT | CR_QUIET, &c, err);
    cr_argv_free(&a);
    if (!ok) {
        return false;
    }
    static unsigned char rgb[W * H * 3];
    static unsigned char grey[W * H];
    static unsigned char prev[W * H];
    size_t n = 0;
    while (n < cap && cr_read_full(c.out, rgb, sizeof rgb)) {
        double r = 0.0;
        double g = 0.0;
        double b = 0.0;
        for (size_t i = 0; i < W * H; i++) {
            const unsigned char *p = rgb + 3 * i;
            r += p[0];
            g += p[1];
            b += p[2];
            grey[i] = (unsigned char)(0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2] + 0.5);
        }
        info->color[3 * n] = (float)(r / (W * H) / 255.0);
        info->color[3 * n + 1] = (float)(g / (W * H) / 255.0);
        info->color[3 * n + 2] = (float)(b / (W * H) / 255.0);
        cr_frame_measures(grey, n > 0 ? prev : NULL, W, H, &info->bright[n], &info->motion[n], &info->sharp[n],
                          &info->thumb[n * CR_THUMB]);
        memcpy(prev, grey, sizeof prev);
        n++;
    }
    bool finished = cr_finish(&c);
    info->n = n;
    if (n == 0) {
        return CR_FAIL(err, "%.300s: no picture could be decoded", clip);
    }
    (void)finished; /* a clip cut short by the camera still gives its frames */
    return true;
}

/* -- cache --------------------------------------------------------------------------------- */

static uint64_t clip_key(const char *clip, int version)
{
    char abs[CR_PATH];
    char text[CR_PATH + 64];
    if (!cr_absolute(clip, abs)) {
        (void)snprintf(abs, sizeof abs, "%s", clip);
    }
    (void)snprintf(text, sizeof text, "%s|%lld|v%d", abs, (long long)cr_file_size(clip), version);
    return cr_hash_str(text, CR_HASH_START);
}

static const char MAGIC[8] = "CRCLIP1";

static bool video_cache_write(const char *path, const struct cr_clipinfo *info)
{
    char tmp[CR_PATH + 8];
    (void)snprintf(tmp, sizeof tmp, "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        return false;
    }
    uint64_t n = info->n;
    bool ok = fwrite(MAGIC, 1, 8, f) == 8 && fwrite(&n, sizeof n, 1, f) == 1 &&
              fwrite(info->bright, sizeof(float), info->n, f) == info->n &&
              fwrite(info->motion, sizeof(float), info->n, f) == info->n &&
              fwrite(info->sharp, sizeof(float), info->n, f) == info->n &&
              fwrite(info->color, sizeof(float), info->n * 3, f) == info->n * 3 &&
              fwrite(info->thumb, sizeof(float), info->n * CR_THUMB, f) == info->n * CR_THUMB;
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return false;
    }
    return true;
}

static bool video_cache_read(const char *path, struct cr_clipinfo *info)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    char magic[8];
    uint64_t n = 0;
    bool ok = fread(magic, 1, 8, f) == 8 && memcmp(magic, MAGIC, 8) == 0 && fread(&n, sizeof n, 1, f) == 1 &&
              n > 0 && n < 100000000 && info_alloc(info, (size_t)n);
    ok = ok && fread(info->bright, sizeof(float), info->n, f) == info->n &&
         fread(info->motion, sizeof(float), info->n, f) == info->n &&
         fread(info->sharp, sizeof(float), info->n, f) == info->n &&
         fread(info->color, sizeof(float), info->n * 3, f) == info->n * 3 &&
         fread(info->thumb, sizeof(float), info->n * CR_THUMB, f) == info->n * CR_THUMB;
    (void)fclose(f);
    return ok;
}

/* -- sound: features and references --------------------------------------------------------- */

/* Per-band onset flux on a log-mel spectrogram (kick to hats): bands x frames. */
static bool flux_features(const float *y, size_t n, struct cr_mel *out)
{
    if (!cr_mel(y, n, SR, 1024, HOP, BANDS, 30.0, 5000.0, out)) {
        return false;
    }
    for (size_t b = 0; b < out->bands; b++) {
        float *row = out->v + b * out->frames;
        float prev = 0.0f;
        for (size_t f = 0; f < out->frames; f++) {
            float v = (float)log1p((double)row[f] * 1000.0);
            float d = f > 0 ? v - prev : 0.0f;
            prev = v;
            row[f] = d > 0.0f ? d : 0.0f;
        }
        cr_gauss(row, out->frames, 1.0);
    }
    return true;
}

struct cr_ref {
    struct cr_song song;
    struct cr_mel feat;  /* of the song played twice in a row, so a window may wrap its end */
    size_t fft_len;      /* power of two >= feature frames + window frames */
    double *spec_re;     /* per band: spectrum of the features, fft_len each */
    double *spec_im;
    double *sum;         /* per band: running sums of the features (frames + 1 each) */
    double *sum2;
    double *profile;     /* 16 points: the song's onset pattern over one beat */
    size_t song_frames;  /* feature frames of one play of the song */
};

/* 8 s and 2 s in feature frames (11025 / 128 = 86.13 a second) */
#define WIN_FRAMES 689
#define WIN_HOP_FRAMES 172

static size_t window_frames(void)
{
    return WIN_FRAMES;
}

/* The onset pattern over one beat, at 16 phases, as z-scores. */
static bool beat_profile(const float *y, size_t n, const double *beat_times, size_t beats, double ibi,
                         double out[16])
{
    struct cr_mel mel = {0};
    if (beats == 0 || !cr_mel(y, n, SR, 2048, HOP, 128, 0.0, SR / 2.0, &mel)) {
        return false;
    }
    double *env = cr_onset_strength(&mel, 2048, HOP);
    size_t frames = mel.frames;
    cr_mel_free(&mel);
    if (env == NULL || frames == 0) {
        free(env);
        return false;
    }
    double mean = 0.0;
    for (int s = 0; s < 16; s++) {
        double sum = 0.0;
        for (size_t k = 0; k < beats; k++) {
            double t = beat_times[k] + (double)s / 16.0 * ibi;
            long i = (long)(t * FPS_A);
            i = i < 0 ? 0 : i >= (long)frames ? (long)frames - 1 : i;
            sum += env[i];
        }
        out[s] = sum / (double)beats;
        mean += out[s] / 16.0;
    }
    free(env);
    double var = 0.0;
    for (int s = 0; s < 16; s++) {
        var += (out[s] - mean) * (out[s] - mean) / 16.0;
    }
    double sd = sqrt(var) + 1e-9;
    for (int s = 0; s < 16; s++) {
        out[s] = (out[s] - mean) / sd;
    }
    return true;
}

struct cr_ref *cr_ref_open(const char *song_path, const char *cache_dir, char err[CR_ERR])
{
    struct cr_ref *ref = calloc(1, sizeof *ref);
    char grid[CR_PATH];
    char name[64];
    if (ref == NULL) {
        (void)CR_FAIL(err, "out of memory");
        return NULL;
    }
    (void)snprintf(name, sizeof name, "ref-%016llx.json", (unsigned long long)clip_key(song_path, SYNC_VERSION));
    bool ok = cr_join(grid, cache_dir, name);
    if (ok && !cr_song_load(grid, &ref->song, err)) {
        ok = cr_song_analyze(song_path, 70.0, 190.0, &ref->song, err) && cr_song_save(&ref->song, grid, err);
    }
    size_t n = 0;
    float *y = ok ? cr_decode_audio(song_path, SR, &n, err) : NULL;
    float *twice = y != NULL ? malloc(2 * n * sizeof *twice) : NULL;
    ok = ok && y != NULL && twice != NULL;
    if (ok) {
        memcpy(twice, y, n * sizeof *y);
        memcpy(twice + n, y, n * sizeof *y);
        ok = flux_features(twice, 2 * n, &ref->feat);
        ref->song_frames = n / HOP;
    }
    if (ok) {
        /* a window starting at any frame of the song needs the song plus one window: the rest
         * of the second play is not looked at, and a shorter transform is twice as fast */
        size_t needed = ref->song_frames + window_frames() + 1;
        if (needed < ref->feat.frames) {
            size_t full = ref->feat.frames;
            for (size_t b = 1; b < BANDS; b++) {
                memmove(ref->feat.v + b * needed, ref->feat.v + b * full, needed * sizeof(float));
            }
            ref->feat.frames = needed;
        }
        size_t frames = ref->feat.frames;
        ref->fft_len = cr_pow2_at_least(frames + window_frames());
        ref->spec_re = calloc(BANDS * ref->fft_len, sizeof(double));
        ref->spec_im = calloc(BANDS * ref->fft_len, sizeof(double));
        ref->sum = calloc(BANDS * (frames + 1), sizeof(double));
        ref->sum2 = calloc(BANDS * (frames + 1), sizeof(double));
        ref->profile = calloc(16, sizeof(double));
        ok = ref->spec_re != NULL && ref->spec_im != NULL && ref->sum != NULL && ref->sum2 != NULL &&
             ref->profile != NULL;
        for (size_t b = 0; ok && b < BANDS; b++) {
            const float *row = ref->feat.v + b * frames;
            double *re = ref->spec_re + b * ref->fft_len;
            double *im = ref->spec_im + b * ref->fft_len;
            double *s = ref->sum + b * (frames + 1);
            double *s2 = ref->sum2 + b * (frames + 1);
            for (size_t f = 0; f < frames; f++) {
                re[f] = (double)row[f];
                s[f + 1] = s[f] + (double)row[f];
                s2[f + 1] = s2[f] + (double)row[f] * (double)row[f];
            }
            cr_fft(re, im, ref->fft_len, false);
        }
        ok = ok && beat_profile(y, n, ref->song.beats, ref->song.count, ref->song.period, ref->profile);
    }
    free(y);
    free(twice);
    if (!ok) {
        if (err[0] == '\0') {
            (void)CR_FAIL(err, "%.300s: could not prepare the reference song", song_path);
        }
        cr_ref_close(ref);
        return NULL;
    }
    return ref;
}

void cr_ref_close(struct cr_ref *ref)
{
    if (ref == NULL) {
        return;
    }
    cr_song_free(&ref->song);
    cr_mel_free(&ref->feat);
    free(ref->spec_re);
    free(ref->spec_im);
    free(ref->sum);
    free(ref->sum2);
    free(ref->profile);
    free(ref);
}

/* For each 8 s window of the clip: where in the song it matches best, and how well. */
static struct cr_window *match_windows(const struct cr_mel *clip, const struct cr_ref *ref, size_t *count)
{
    size_t wn = window_frames();
    size_t wh = WIN_HOP_FRAMES;
    size_t nref = ref->song_frames;
    size_t frames = ref->feat.frames;
    size_t len = ref->fft_len;
    *count = 0;
    if (clip->frames < wn || nref == 0 || nref + wn > frames) {
        return NULL;
    }
    size_t windows = (clip->frames - wn) / wh + 1;
    struct cr_window *out = calloc(windows, sizeof *out);
    double *re = malloc(len * sizeof *re);
    double *im = malloc(len * sizeof *im);
    double *r = malloc(nref * sizeof *r);
    if (out == NULL || re == NULL || im == NULL || r == NULL) {
        free(out);
        free(re);
        free(im);
        free(r);
        return NULL;
    }
    for (size_t w = 0; w < windows; w++) {
        size_t s = w * wh;
        memset(r, 0, nref * sizeof *r);
        for (size_t b = 0; b < BANDS; b++) {
            const float *a = clip->v + b * clip->frames + s;
            double mean = 0.0;
            double var = 0.0;
            for (size_t i = 0; i < wn; i++) {
                mean += (double)a[i];
            }
            mean /= (double)wn;
            for (size_t i = 0; i < wn; i++) {
                var += ((double)a[i] - mean) * ((double)a[i] - mean);
            }
            double sd = sqrt(var / (double)wn) + 1e-9;
            memset(re, 0, len * sizeof *re);
            memset(im, 0, len * sizeof *im);
            for (size_t i = 0; i < wn; i++) {
                re[i] = ((double)a[i] - mean) / sd;
            }
            cr_fft(re, im, len, false);
            const double *br = ref->spec_re + b * len;
            const double *bi = ref->spec_im + b * len;
            for (size_t i = 0; i < len; i++) { /* conj(A) * B */
                double x = re[i] * br[i] + im[i] * bi[i];
                double y = re[i] * bi[i] - im[i] * br[i];
                re[i] = x;
                im[i] = y;
            }
            cr_fft(re, im, len, true);
            const double *c1 = ref->sum + b * (frames + 1);
            const double *c2 = ref->sum2 + b * (frames + 1);
            for (size_t k = 0; k < nref; k++) {
                double mu = (c1[k + wn] - c1[k]) / (double)wn;
                double v = (c2[k + wn] - c2[k]) / (double)wn - mu * mu;
                r[k] += re[k] / ((double)wn * sqrt(v > 1e-12 ? v : 1e-12));
            }
        }
        size_t best = 0;
        for (size_t k = 0; k < nref; k++) {
            r[k] /= BANDS;
            if (r[k] > r[best]) {
                best = k;
            }
        }
        double frac = 0.0;
        if (best > 0 && best + 1 < nref) { /* the peak between two frames */
            double den = r[best - 1] - 2.0 * r[best] + r[best + 1];
            frac = den < 0.0 ? 0.5 * (r[best - 1] - r[best + 1]) / den : 0.0;
        }
        double off = fmod(((double)best + frac - (double)s) / FPS_A, ref->song.duration);
        out[w].t0 = (double)s / FPS_A;
        out[w].t1 = (double)(s + wn) / FPS_A;
        out[w].offset = off < 0.0 ? off + ref->song.duration : off;
        out[w].score = r[best];
    }
    free(re);
    free(im);
    free(r);
    *count = windows;
    return out;
}

static double phase_distance(double a, double b)
{
    return fabs(fmod(a - b + 1.5, 1.0) - 0.5);
}

struct cr_clip_beat *cr_sync_beats(const struct cr_window *windows, size_t count, const struct cr_song *song,
                                   double clip_duration, size_t *beat_count, double *share)
{
    *beat_count = 0;
    *share = 0.0;
    double ibi = song->period;
    /* Repetitive music can fool single windows: keep those that agree with the majority on the
     * beat phase (the most voted of 50 candidate phases, within 8 % of a beat). */
    int best_votes = 0;
    double mode = 0.0;
    for (int c = 0; c < 50; c++) {
        double cand = (double)c / 50.0;
        int votes = 0;
        for (size_t i = 0; i < count; i++) {
            if (windows[i].score >= R_MIN && phase_distance(fmod(windows[i].offset / ibi, 1.0), cand) < 0.08) {
                votes++;
            }
        }
        if (votes > best_votes) {
            best_votes = votes;
            mode = cand;
        }
    }
    if (best_votes < 2 || count == 0) {
        *share = count > 0 ? (double)best_votes / (double)count : 0.0;
        return NULL;
    }
    *share = (double)best_votes / (double)count;
    /* every beat of every agreeing window, then one per tenth of a second of clip (windows
     * overlap: the later window's reading of a beat wins) */
    size_t cap = (size_t)best_votes * 2 * song->count + 1;
    struct cr_clip_beat *all = calloc(cap, sizeof *all);
    if (all == NULL) {
        return NULL;
    }
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        const struct cr_window *w = &windows[i];
        if (w->score < R_MIN || phase_distance(fmod(w->offset / ibi, 1.0), mode) >= 0.08) {
            continue;
        }
        for (int k = 0; k < 2; k++) { /* a window may wrap the end of the song */
            for (size_t j = 0; j < song->count && n < cap; j++) {
                double st = song->beats[j] + (double)k * song->duration;
                if (st < w->t0 + w->offset || st >= w->t1 + w->offset) {
                    continue;
                }
                double ct = round((st - w->offset) * 1000.0) / 1000.0;
                if (ct < 0.0 || ct > clip_duration) {
                    continue;
                }
                all[n].t = ct;
                all[n].bar_pos = (int)((j + 4 - (size_t)song->bar_phase % 4) % 4);
                n++;
            }
        }
    }
    /* a stable sort keeps the windows' order inside one tenth; the last of each tenth is kept */
    for (size_t i = 1; i < n; i++) {
        struct cr_clip_beat x = all[i];
        size_t j = i;
        while (j > 0 && lround(all[j - 1].t * 10.0) > lround(x.t * 10.0)) {
            all[j] = all[j - 1];
            j--;
        }
        all[j] = x;
    }
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        if (i + 1 == n || lround(all[i + 1].t * 10.0) != lround(all[i].t * 10.0)) {
            all[kept++] = all[i];
        }
    }
    *beat_count = kept;
    if (kept == 0) {
        free(all);
        return NULL;
    }
    return all;
}

/* Independent check: the clip's onset pattern over one beat must match the song's without a
 * half-beat shift (catches locks on the off-beat). */
static bool profile_ok(const float *y, size_t n, const struct cr_ref *ref, struct cr_clipinfo *info)
{
    double cp[16];
    double *times = malloc((info->beat_count > 0 ? info->beat_count : 1) * sizeof *times);
    if (times == NULL) {
        return false;
    }
    for (size_t i = 0; i < info->beat_count; i++) {
        times[i] = info->beats[i].t;
    }
    bool ok = beat_profile(y, n, times, info->beat_count, ref->song.period, cp);
    free(times);
    if (!ok) {
        return false;
    }
    double sc[16];
    int top = 0;
    for (int k = 0; k < 16; k++) {
        sc[k] = 0.0;
        for (int i = 0; i < 16; i++) {
            sc[k] += cp[(i + k) % 16] * ref->profile[i] / 16.0;
        }
        if (sc[k] > sc[top]) {
            top = k;
        }
    }
    info->profile[0] = round(sc[0] * 1000.0) / 1000.0;
    info->profile[1] = round(sc[8] * 1000.0) / 1000.0;
    return (top == 0 || top == 1 || top == 15) && sc[0] > sc[8] + 0.03;
}

static void clear_sync(struct cr_clipinfo *info)
{
    free(info->beats);
    info->beats = NULL;
    info->beat_count = 0;
    info->ref[0] = '\0';
    info->share = 0.0;
    info->ibi = 0.0;
}

static void find_sync(const char *clip, struct cr_ref *const *refs, size_t ref_count, struct cr_clipinfo *info)
{
    char err[CR_ERR] = "";
    size_t n = 0;
    float *y = cr_decode_audio(clip, SR, &n, err);
    struct cr_mel feat = {0};
    double duration = (double)n / SR;
    if (y == NULL || duration < WIN || !flux_features(y, n, &feat)) {
        free(y);
        return;
    }
    const struct cr_ref *best_ref = NULL;
    for (size_t r = 0; r < ref_count; r++) {
        size_t windows = 0;
        size_t beats = 0;
        double share = 0.0;
        struct cr_window *w = match_windows(&feat, refs[r], &windows);
        struct cr_clip_beat *b = w != NULL ? cr_sync_beats(w, windows, &refs[r]->song, duration, &beats, &share) : NULL;
        free(w);
        if (b != NULL && (best_ref == NULL || share > info->share)) {
            free(info->beats);
            info->beats = b;
            info->beat_count = beats;
            info->share = share;
            info->ibi = refs[r]->song.period;
            (void)snprintf(info->ref, sizeof info->ref, "%s", refs[r]->song.path);
            best_ref = refs[r];
        } else {
            free(b);
        }
    }
    if (best_ref == NULL || info->share < 0.35 || !profile_ok(y, n, best_ref, info)) {
        double p0 = info->profile[0];
        double p1 = info->profile[1];
        clear_sync(info);
        info->profile[0] = p0;
        info->profile[1] = p1;
    }
    cr_mel_free(&feat);
    free(y);
}

static bool sync_cache_write(const char *path, const struct cr_clipinfo *info)
{
    json_t *beats = json_array();
    for (size_t i = 0; beats != NULL && i < info->beat_count; i++) {
        (void)json_array_append_new(beats, json_pack("[f,i]", info->beats[i].t, info->beats[i].bar_pos));
    }
    json_t *root = json_pack("{s:s, s:o, s:f, s:f, s:[f,f]}", "ref", info->ref, "beats", beats, "share", info->share,
                             "ibi", info->ibi, "profile", info->profile[0], info->profile[1]);
    if (root == NULL) {
        return false;
    }
    char *text = json_dumps(root, JSON_COMPACT);
    json_decref(root);
    char err[CR_ERR];
    bool ok = text != NULL && cr_write_file(path, text, strlen(text), err);
    free(text);
    return ok;
}

static bool sync_cache_read(const char *path, struct cr_clipinfo *info)
{
    json_t *root = json_load_file(path, 0, NULL);
    const json_t *beats = json_object_get(root, "beats");
    const char *ref = json_string_value(json_object_get(root, "ref"));
    if (!json_is_object(root) || !json_is_array(beats) || ref == NULL) {
        json_decref(root);
        return false;
    }
    size_t n = json_array_size(beats);
    info->beats = n > 0 ? calloc(n, sizeof *info->beats) : NULL;
    info->beat_count = info->beats != NULL ? n : 0;
    for (size_t i = 0; i < info->beat_count; i++) {
        const json_t *b = json_array_get(beats, i);
        info->beats[i].t = json_number_value(json_array_get(b, 0));
        info->beats[i].bar_pos = (int)json_integer_value(json_array_get(b, 1));
    }
    (void)snprintf(info->ref, sizeof info->ref, "%s", ref);
    info->share = json_number_value(json_object_get(root, "share"));
    info->ibi = json_number_value(json_object_get(root, "ibi"));
    info->profile[0] = json_number_value(json_array_get(json_object_get(root, "profile"), 0));
    info->profile[1] = json_number_value(json_array_get(json_object_get(root, "profile"), 1));
    json_decref(root);
    return true;
}

bool cr_clipinfo_get(const char *clip, const char *cache_dir, struct cr_ref *const *refs, size_t ref_count,
                     struct cr_clipinfo *out, char err[CR_ERR])
{
    char name[96];
    char path[CR_PATH];
    memset(out, 0, sizeof *out);
    if (!cr_mkdirs(cache_dir)) {
        return CR_FAIL(err, "%.300s: cannot create the cache directory", cache_dir);
    }
    uint64_t key = clip_key(clip, VIDEO_VERSION);
    (void)snprintf(name, sizeof name, "%016llx.clip", (unsigned long long)key);
    if (!cr_join(path, cache_dir, name)) {
        return CR_FAIL(err, "path too long");
    }
    if (!video_cache_read(path, out)) {
        struct cr_probe probe;
        cr_clipinfo_free(out);
        if (!cr_probe(clip, &probe, err) || !measure_video(clip, probe.duration_ms, out, err)) {
            cr_clipinfo_free(out);
            return false;
        }
        (void)video_cache_write(path, out);
    }
    if (ref_count == 0) {
        return true;
    }
    /* the sync depends on which songs it was matched against */
    uint64_t rk = CR_HASH_START;
    for (size_t r = 0; r < ref_count; r++) {
        rk = cr_hash_str(refs[r]->song.path, rk);
    }
    (void)snprintf(name, sizeof name, "%016llx.sync%d-%08llx.json", (unsigned long long)key, SYNC_VERSION,
                   (unsigned long long)(rk & 0xffffffffU));
    if (!cr_join(path, cache_dir, name)) {
        return CR_FAIL(err, "path too long");
    }
    if (!sync_cache_read(path, out)) {
        clear_sync(out);
        find_sync(clip, refs, ref_count, out);
        (void)sync_cache_write(path, out);
    }
    return true;
}

void cr_clipinfo_free(struct cr_clipinfo *info)
{
    free(info->bright);
    free(info->motion);
    free(info->sharp);
    free(info->color);
    free(info->thumb);
    free(info->beats);
    memset(info, 0, sizeof *info);
}
