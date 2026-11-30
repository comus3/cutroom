#include "beat.h"

#include <jansson.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"
#include "fft.h"
#include "media.h"

#define RATE 22050
#define HOP 128
#define NFFT 2048

/* First guess of the tempo: the strongest repetition of the onset envelope between the bounds,
 * with a preference for tempos near 120 bpm (one octave wide) so that a song is not read at half
 * or double speed, and counting the repetitions at two and four beats as support. */
static double guess_period(const double *ac, size_t n, double fps, double bpm_lo, double bpm_hi)
{
    size_t lo = (size_t)(60.0 / bpm_hi * fps);
    size_t hi = (size_t)(60.0 / bpm_lo * fps);
    double best = -1e300;
    size_t best_lag = 0;
    for (size_t lag = lo > 1 ? lo : 1; lag <= hi && 4 * lag + 3 < n; lag++) {
        double bpm = 60.0 * fps / (double)lag;
        double octaves = log2(bpm / 120.0);
        double prior = exp(-0.5 * octaves * octaves);
        /* the true period is rarely a whole number of frames: at two and four beats the peak
         * may sit a frame or two beside the multiple of this lag */
        double two = ac[2 * lag];
        double four = ac[4 * lag];
        for (size_t d = 1; d <= 2; d++) {
            if (d == 1) {
                two = fmax(two, fmax(ac[2 * lag - 1], ac[2 * lag + 1]));
            }
            four = fmax(four, fmax(ac[4 * lag - d], ac[4 * lag + d]));
        }
        double score = (ac[lag] + 0.5 * two + 0.25 * four) * prior;
        if (score > best) {
            best = score;
            best_lag = lag;
        }
    }
    return best_lag > 0 ? (double)best_lag / fps : 0.0;
}

/* Mean onset strength on a grid: beats k (a range) of period P starting at ph. */
static double grid_mean(const double *onset, size_t frames, double fps, double ph, double period, size_t k0,
                        size_t k1)
{
    double sum = 0.0;
    size_t used = 0;
    for (size_t k = k0; k < k1; k++) {
        /* a twentieth of a frame is the resolution the phase search works at */
        double pos = floor((ph + (double)k * period) * fps * 20.0) / 20.0;
        if (pos >= 0.0 && pos < (double)frames) {
            sum += cr_sample(onset, frames, pos);
            used++;
        }
    }
    return used > 0 ? sum / (double)used : 0.0;
}

bool cr_fit_grid(const double *onset, size_t frames, double fps, double duration, double bpm_lo, double bpm_hi,
                 struct cr_grid *out)
{
    double *ac = malloc((frames > 0 ? frames : 1) * sizeof *ac);
    if (ac == NULL || frames < 64 || !cr_autocorr(onset, frames, ac)) {
        free(ac);
        return false;
    }
    double p0 = guess_period(ac, frames, fps, bpm_lo, bpm_hi);
    /* Period: the repetition at a lag of 8 beats over the whole song (far finer than one beat's
     * lag), refined between frames with a parabola through the peak. */
    size_t lo = (size_t)(8.0 * p0 * 0.95 * fps);
    size_t hi = (size_t)(8.0 * p0 * 1.05 * fps);
    if (p0 <= 0.0 || lo < 1 || hi + 1 >= frames) {
        free(ac);
        return false;
    }
    size_t lag = lo;
    for (size_t i = lo; i < hi; i++) {
        if (ac[i] > ac[lag]) {
            lag = i;
        }
    }
    double y0 = ac[lag - 1];
    double y1 = ac[lag];
    double y2 = ac[lag + 1];
    double den = y0 - 2.0 * y1 + y2;
    double fine = (double)lag + (fabs(den) > 1e-12 ? 0.5 * (y0 - y2) / den : 0.0);
    free(ac);
    double period = fine / fps / 8.0;
    size_t beats = (size_t)(duration / period) + 2;

    /* Phase: the offset whose grid collects the most onset energy (kick and snare dominate on
     * the beat), in steps of a millisecond. */
    enum { MAX_STEPS = 4096 }; /* a beat of four seconds: slower than any music */
    static double scores[MAX_STEPS];
    size_t steps = (size_t)(period / 0.001);
    double best = -1.0;
    size_t best_step = 0;
    if (steps < 2 || steps > MAX_STEPS) {
        return false;
    }
    for (size_t s = 0; s < steps; s++) {
        scores[s] = grid_mean(onset, frames, fps, (double)s * 0.001, period, 0, beats);
        if (scores[s] > best) {
            best = scores[s];
            best_step = s;
        }
    }
    double phase = (double)best_step * 0.001;
    double half = scores[(best_step + steps / 2) % steps];
    if (best <= 0.0) {
        return false;
    }

    /* Refine the period: the best local phase of every 30 s stretch must not drift along the
     * song. The slope of that drift is the period's error. */
    for (int pass = 0; pass < 2; pass++) {
        double xs[512];
        double ys[512];
        size_t chunks = 0;
        for (double c0 = 0.0; c0 < duration - 20.0 && chunks < 512; c0 += 30.0) {
            size_t k0 = 0;
            while (k0 < beats && phase + (double)k0 * period < c0) {
                k0++;
            }
            size_t k1 = k0;
            while (k1 < beats && phase + (double)k1 * period < c0 + 30.0) {
                k1++;
            }
            if (k1 - k0 < 20) {
                continue;
            }
            double top = -1.0;
            double top_d = 0.0;
            for (int di = -60; di <= 60; di++) {
                double d = (double)di * 0.001;
                double v = grid_mean(onset, frames, fps, phase + d, period, k0, k1);
                if (v > top) {
                    top = v;
                    top_d = d;
                }
            }
            xs[chunks] = ((double)k0 + (double)(k1 - 1)) / 2.0;
            ys[chunks] = top_d;
            chunks++;
        }
        double slope;
        double intercept;
        if (!cr_line_fit(xs, ys, chunks, &slope, &intercept)) {
            break; /* a song too short to measure drift keeps the first fit */
        }
        period += slope;
        phase += intercept;
    }
    while (phase < 0.0) {
        phase += period;
    }
    while (phase >= period) {
        phase -= period;
    }
    out->period = period;
    out->phase = phase;
    out->contrast = half > 1e-12 ? best / half : 99.0;
    return true;
}

/* 0..1 between the 5th and 95th percentile, rounded to four decimals. */
static void normalise(double *v, size_t n)
{
    double lo = cr_percentile(v, n, 5.0);
    double hi = cr_percentile(v, n, 95.0);
    double span = hi - lo > 1e-9 ? hi - lo : 1e-9;
    for (size_t i = 0; i < n; i++) {
        v[i] = round(cr_clamp((v[i] - lo) / span, 0.0, 1.0) * 10000.0) / 10000.0;
    }
}

static void scale_to_max(double *v, size_t n)
{
    double top = 0.0;
    for (size_t i = 0; i < n; i++) {
        top = v[i] > top ? v[i] : top;
    }
    for (size_t i = 0; i < n; i++) {
        v[i] = top > 0.0 ? round(v[i] / top * 1000.0) / 1000.0 : 0.0;
    }
}

static bool song_alloc(struct cr_song *s, size_t count)
{
    size_t n = count > 0 ? count : 1;
    s->count = count;
    s->beats = calloc(n, sizeof *s->beats);
    s->energy = calloc(n, sizeof *s->energy);
    s->punch = calloc(n, sizeof *s->punch);
    s->low = calloc(n, sizeof *s->low);
    s->full = calloc(n, sizeof *s->full);
    s->downbeat = calloc(n, sizeof *s->downbeat);
    return s->beats != NULL && s->energy != NULL && s->punch != NULL && s->low != NULL && s->full != NULL &&
           s->downbeat != NULL;
}

/* Per-beat measures from the frame-wise ones. */
static void per_beat(struct cr_song *s, const double *onset, const double *rms, const double *lowband,
                     const double *allband, size_t frames, double fps)
{
    for (size_t i = 0; i < s->count; i++) {
        double a = s->beats[i];
        double b = i + 1 < s->count ? s->beats[i + 1] : s->duration;
        size_t f0 = (size_t)ceil(a * fps);
        size_t f1 = (size_t)ceil(b * fps);
        f1 = f1 > frames ? frames : f1;
        double e = 0.0;
        double lo = 0.0;
        double all = 0.0;
        double top = 0.0;
        for (size_t f = f0; f < f1; f++) {
            e += rms[f];
            lo += lowband[f];
            all += allband[f];
        }
        size_t o0 = (size_t)floor(a * fps);
        size_t o1 = (size_t)floor(b * fps);
        o1 = o1 > o0 ? o1 : o0 + 1;
        for (size_t f = o0; f < o1 && f < frames; f++) {
            top = onset[f] > top ? onset[f] : top;
        }
        double span = f1 > f0 ? (double)(f1 - f0) : 1.0;
        s->energy[i] = f1 > f0 ? e / span : 0.0;
        s->low[i] = f1 > f0 ? lo / span : 0.0;
        s->full[i] = f1 > f0 ? all / span : 0.0;
        s->punch[i] = top;
    }
    normalise(s->energy, s->count);
    normalise(s->punch, s->count);
    scale_to_max(s->low, s->count);
    scale_to_max(s->full, s->count);
}

/* Bars and phrases: which of the 4 beat offsets carries the strongest onsets, and at which of
 * the 16 offsets the energy changes most from one 16-beat block to the next. */
static void bars(struct cr_song *s)
{
    double best = -1.0;
    for (int k = 0; k < 4; k++) {
        double sum = 0.0;
        size_t n = 0;
        for (size_t i = (size_t)k; i < s->count; i += 4) {
            sum += s->punch[i];
            n++;
        }
        if (n > 0 && sum / (double)n > best) {
            best = sum / (double)n;
            s->bar_phase = k;
        }
    }
    for (size_t i = 0; i < s->count; i++) {
        s->downbeat[i] = i % 4 == (size_t)s->bar_phase;
    }
    best = -1.0;
    for (int off = 0; off < 16; off++) {
        double change = 0.0;
        double prev = 0.0;
        bool have = false;
        for (size_t i = (size_t)off; i + 16 < s->count; i += 16) {
            double mean = 0.0;
            for (size_t k = 0; k < 16; k++) {
                mean += s->full[i + k];
            }
            mean /= 16.0;
            change += have ? fabs(mean - prev) : 0.0;
            prev = mean;
            have = true;
        }
        if (change > best) {
            best = change;
            s->phrase16 = off;
        }
    }
}

bool cr_song_analyze(const char *path, double bpm_lo, double bpm_hi, struct cr_song *out, char err[CR_ERR])
{
    memset(out, 0, sizeof *out);
    size_t n = 0;
    float *y = cr_decode_audio(path, RATE, &n, err);
    if (y == NULL) {
        return false;
    }
    if (!cr_absolute(path, out->path)) {
        (void)snprintf(out->path, sizeof out->path, "%s", path);
    }
    out->duration = (double)n / RATE;
    double fps = (double)RATE / HOP;
    struct cr_mel mel = {0};
    size_t rms_frames = 0;
    double *onset = NULL;
    double *rms = NULL;
    double *lowband = NULL;
    double *allband = NULL;
    bool ok = cr_mel(y, n, RATE, NFFT, HOP, 128, 0.0, RATE / 2.0, &mel);
    if (ok) {
        onset = cr_onset_strength(&mel, NFFT, HOP);
        rms = cr_rms(y, n, NFFT, HOP, &rms_frames);
        lowband = calloc(mel.frames, sizeof *lowband);
        allband = calloc(mel.frames, sizeof *allband);
        ok = onset != NULL && rms != NULL && lowband != NULL && allband != NULL;
    }
    free(y);
    if (!ok) {
        (void)CR_FAIL(err, "out of memory analysing the song");
    }
    struct cr_grid grid = {0};
    if (ok && !cr_fit_grid(onset, mel.frames, fps, out->duration, bpm_lo, bpm_hi, &grid)) {
        ok = CR_FAIL(err, "no steady beat found (too short, or silent)");
    }
    if (ok) {
        /* band energies: amplitude-like (square root of power), under 150 Hz and everything.
         * The first mel bands are 0..~150 Hz wide enough for a kick. */
        size_t low_bands = 0;
        for (size_t b = 0; b < mel.bands; b++) {
            /* Slaney bands below 1 kHz are linear: band b is centred near (b + 1) * 1000 / 15 / 10 */
            if ((double)(b + 1) * (RATE / 2.0) / 128.0 * 0.6 < 150.0) {
                low_bands = b + 1;
            }
        }
        low_bands = low_bands < 2 ? 2 : low_bands;
        for (size_t f = 0; f < mel.frames; f++) {
            for (size_t b = 0; b < mel.bands; b++) {
                double a = sqrt((double)mel.v[b * mel.frames + f]);
                allband[f] += a;
                lowband[f] += b < low_bands ? a : 0.0;
            }
        }
        out->period = grid.period;
        out->phase = grid.phase;
        out->bpm = 60.0 / grid.period;
        out->contrast = grid.contrast;
        size_t count = 0;
        while (grid.phase + (double)count * grid.period < out->duration) {
            count++;
        }
        ok = song_alloc(out, count) || CR_FAIL(err, "out of memory");
        if (ok) {
            for (size_t i = 0; i < count; i++) {
                out->beats[i] = grid.phase + (double)i * grid.period;
            }
            size_t frames = mel.frames < rms_frames ? mel.frames : rms_frames;
            per_beat(out, onset, rms, lowband, allband, frames, fps);
            bars(out);
        }
    }
    cr_mel_free(&mel);
    free(onset);
    free(rms);
    free(lowband);
    free(allband);
    if (!ok) {
        cr_song_free(out);
    }
    return ok;
}

static json_t *numbers(const double *v, size_t n, double unit)
{
    json_t *a = json_array();
    for (size_t i = 0; a != NULL && i < n; i++) {
        (void)json_array_append_new(a, json_real(round(v[i] / unit) * unit));
    }
    return a;
}

bool cr_song_save(const struct cr_song *s, const char *json_path, char err[CR_ERR])
{
    json_t *down = json_array();
    for (size_t i = 0; down != NULL && i < s->count; i++) {
        (void)json_array_append_new(down, json_boolean(s->downbeat[i]));
    }
    /* "tempo", "beats", "energy", "punch", "downbeat" and "bpm", "beat_period", "phase", "low",
     * "full", "phrase16_offset_beats" are the names earlier tools wrote: both sets are kept */
    json_t *root = json_pack("{s:s, s:f, s:f, s:f, s:f, s:f, s:f, s:i, s:i, s:o, s:o, s:o, s:o, s:o, s:o}", "song",
                             s->path, "duration", s->duration, "tempo", s->bpm, "bpm", s->bpm, "beat_period",
                             s->period, "phase", s->phase, "contrast", round(s->contrast * 100.0) / 100.0,
                             "bar_phase", s->bar_phase, "phrase16_offset_beats", s->phrase16, "beats",
                             numbers(s->beats, s->count, 0.0001), "energy", numbers(s->energy, s->count, 0.0001),
                             "punch", numbers(s->punch, s->count, 0.0001), "low", numbers(s->low, s->count, 0.001),
                             "full", numbers(s->full, s->count, 0.001), "downbeat", down);
    if (root == NULL) {
        return CR_FAIL(err, "out of memory");
    }
    char *text = json_dumps(root, JSON_COMPACT | JSON_REAL_PRECISION(10));
    json_decref(root);
    if (text == NULL) {
        return CR_FAIL(err, "out of memory");
    }
    bool ok = cr_write_file(json_path, text, strlen(text), err);
    free(text);
    return ok;
}

static bool read_numbers(const json_t *a, double *out, size_t n)
{
    if (!json_is_array(a) || json_array_size(a) != n) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        const json_t *v = json_array_get(a, i);
        if (!json_is_number(v)) {
            return false;
        }
        out[i] = json_number_value(v);
    }
    return true;
}

bool cr_song_load(const char *json_path, struct cr_song *out, char err[CR_ERR])
{
    memset(out, 0, sizeof *out);
    json_error_t je;
    json_t *root = json_load_file(json_path, 0, &je);
    if (!json_is_object(root)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: %s", json_path, je.text);
    }
    const json_t *beats = json_object_get(root, "beats");
    const char *song = json_string_value(json_object_get(root, "song"));
    size_t n = json_array_size(beats);
    bool ok = n >= 2 && song_alloc(out, n) && read_numbers(beats, out->beats, n);
    if (ok) {
        (void)snprintf(out->path, sizeof out->path, "%s", song != NULL ? song : "");
        out->duration = json_number_value(json_object_get(root, "duration"));
        /* files of the first tools have only some of the fields: the rest is derived or flat */
        const json_t *period = json_object_get(root, "beat_period");
        out->period = json_is_number(period) ? json_number_value(period)
                                             : (out->beats[n - 1] - out->beats[0]) / (double)(n - 1);
        out->phase = out->beats[0];
        out->bpm = 60.0 / out->period;
        out->contrast = json_number_value(json_object_get(root, "contrast"));
        out->phrase16 = (int)json_integer_value(json_object_get(root, "phrase16_offset_beats"));
        (void)read_numbers(json_object_get(root, "energy"), out->energy, n);
        (void)read_numbers(json_object_get(root, "punch"), out->punch, n);
        (void)read_numbers(json_object_get(root, "low"), out->low, n);
        (void)read_numbers(json_object_get(root, "full"), out->full, n);
        const json_t *down = json_object_get(root, "downbeat");
        out->bar_phase = 0;
        bool found = false;
        for (size_t i = 0; i < n; i++) {
            out->downbeat[i] = json_array_size(down) == n ? json_is_true(json_array_get(down, i)) : i % 4 == 0;
            if (out->downbeat[i] && !found) {
                out->bar_phase = (int)(i % 4);
                found = true;
            }
        }
        ok = out->duration > 0.0 && out->period > 0.0;
    }
    json_decref(root);
    if (!ok) {
        cr_song_free(out);
        return CR_FAIL(err, "%.300s: not a beat grid file", json_path);
    }
    return true;
}

void cr_song_free(struct cr_song *s)
{
    free(s->beats);
    free(s->energy);
    free(s->punch);
    free(s->low);
    free(s->full);
    free(s->downbeat);
    memset(s, 0, sizeof *s);
}
