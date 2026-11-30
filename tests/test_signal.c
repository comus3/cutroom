/* Signal processing, the beat fit, clip sync, and the planner, on made-up data with known answers. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "beat.h"
#include "check.h"
#include "clipinfo.h"
#include "dsp.h"
#include "fft.h"
#include "plan.h"

#define PI 3.14159265358979323846
#define NEAR(a, b, tol) (fabs((double)(a) - (double)(b)) < (tol))

static void test_fft(void)
{
    enum { N = 64 };
    double re[N];
    double im[N];
    double keep[N];
    for (int i = 0; i < N; i++) {
        re[i] = keep[i] = cos(2.0 * PI * 5.0 * i / N) + 0.5 * sin(2.0 * PI * 9.0 * i / N) + 0.25;
        im[i] = 0.0;
    }
    cr_fft(re, im, N, false);
    /* a cosine at bin 5 (amplitude 1), a sine at bin 9 (0.5), a constant (0.25) */
    CHECK(NEAR(re[0], 0.25 * N, 1e-9) && NEAR(re[5], N / 2.0, 1e-9) && NEAR(im[9], -0.25 * N, 1e-9));
    CHECK(NEAR(re[3], 0.0, 1e-9) && NEAR(im[3], 0.0, 1e-9) && NEAR(re[N - 5], N / 2.0, 1e-9));
    cr_fft(re, im, N, true);
    for (int i = 0; i < N; i++) {
        CHECK(NEAR(re[i], keep[i], 1e-12) && NEAR(im[i], 0.0, 1e-12));
    }
    double one_r = 3.0;
    double one_i = 0.0;
    cr_fft(&one_r, &one_i, 1, false);
    CHECK(one_r == 3.0 && cr_pow2_at_least(1) == 1 && cr_pow2_at_least(5) == 8 && cr_pow2_at_least(64) == 64);
    /* a second size after the first (the rotation table is rebuilt) */
    double r2[8] = {1, 0, 0, 0, 0, 0, 0, 0};
    double i2[8] = {0};
    cr_fft(r2, i2, 8, false);
    for (int i = 0; i < 8; i++) {
        CHECK(NEAR(r2[i], 1.0, 1e-12) && NEAR(i2[i], 0.0, 1e-12));
    }
}

static void test_correlations(void)
{
    enum { N = 200 };
    double x[N];
    double ac[N];
    for (int i = 0; i < N; i++) {
        x[i] = i % 20 == 0 ? 1.0 : 0.0; /* a pulse every 20 samples */
    }
    CHECK(cr_autocorr(x, N, ac));
    int best = 1;
    for (int lag = 1; lag < 60; lag++) {
        best = ac[lag] > ac[best] ? lag : best;
    }
    CHECK(best == 20 && ac[0] > ac[20] && ac[10] < 0.0);
    /* a short piece is found where it was taken from, with a perfect score */
    float b[300];
    unsigned seed = 1;
    for (int i = 0; i < 300; i++) {
        seed = seed * 1103515245u + 12345u;
        b[i] = (float)((seed >> 16) & 0xff) / 255.0f;
    }
    double out[300];
    CHECK(cr_ncc(b + 137, 40, b, 300, out));
    int at = 0;
    for (int k = 0; k <= 260; k++) {
        at = out[k] > out[at] ? k : at;
    }
    CHECK(at == 137 && NEAR(out[137], 1.0, 1e-6) && out[50] < 0.6);
    CHECK(!cr_ncc(b, 40, b, 30, out));
}

static void test_statistics(void)
{
    const double v[5] = {5, 1, 4, 2, 3};
    CHECK(cr_median(v, 5) == 3.0 && cr_percentile(v, 5, 0) == 1.0 && cr_percentile(v, 5, 100) == 5.0);
    CHECK(NEAR(cr_percentile(v, 5, 90), 4.6, 1e-12) && cr_percentile(v, 0, 50) == 0.0);
    const double curve[3] = {0, 10, 20};
    CHECK(cr_sample(curve, 3, 0.5) == 5.0 && cr_sample(curve, 3, -1) == 0.0 && cr_sample(curve, 3, 9) == 20.0);
    const double xs[4] = {0, 1, 2, 3};
    const double ys[4] = {1, 3, 5, 7};
    double slope;
    double icept;
    CHECK(cr_line_fit(xs, ys, 4, &slope, &icept) && NEAR(slope, 2.0, 1e-12) && NEAR(icept, 1.0, 1e-12));
    CHECK(!cr_line_fit(xs, ys, 1, &slope, &icept));
    float row[9] = {0, 0, 0, 0, 9, 0, 0, 0, 0};
    cr_gauss(row, 9, 1.0);
    float sum = 0;
    for (int i = 0; i < 9; i++) {
        sum += row[i];
    }
    CHECK(NEAR(sum, 9.0, 1e-3) && row[4] > row[3] && NEAR(row[3], row[5], 1e-6) && row[3] > row[2]);
}

/* A tone gives its energy to the mel bands around its pitch. */
static void test_mel(void)
{
    enum { RATE = 22050, N = RATE };
    static float y[N];
    for (int i = 0; i < N; i++) {
        y[i] = (float)sin(2.0 * PI * 1000.0 * i / RATE);
    }
    struct cr_mel mel;
    CHECK(cr_mel(y, N, RATE, 2048, 512, 40, 0.0, RATE / 2.0, &mel));
    CHECK(mel.bands == 40 && mel.frames == 1 + N / 512);
    size_t top = 0;
    size_t f = mel.frames / 2;
    for (size_t b = 0; b < mel.bands; b++) {
        top = mel.v[b * mel.frames + f] > mel.v[top * mel.frames + f] ? b : top;
    }
    /* 1 kHz is mel 15 of ~45.2 for 11 kHz: band 12 or 13 of 40 */
    CHECK(top >= 11 && top <= 14);
    CHECK(mel.v[(top + 8) * mel.frames + f] < mel.v[top * mel.frames + f] / 1000.0f);
    size_t frames = 0;
    double *rms = cr_rms(y, N, 2048, 512, &frames);
    CHECK(rms != NULL && frames == mel.frames && NEAR(rms[f], sqrt(0.5), 0.01));
    free(rms);
    cr_mel_free(&mel);
}

/* An onset envelope with a pulse on every beat: the fit finds the period and the phase. */
static void fit_case(double bpm, double phase, double seconds, double bpm_lo)
{
    double fps = 22050.0 / 128.0;
    size_t frames = (size_t)lround(seconds * fps);
    double *onset = calloc(frames, sizeof *onset);
    CHECK(onset != NULL);
    if (onset == NULL) {
        return;
    }
    double period = 60.0 / bpm;
    size_t beat = 0;
    for (double t = phase; t < seconds; t += period, beat++) {
        double pos = t * fps;
        size_t i = (size_t)pos;
        double frac = pos - (double)i;
        double strength = beat % 4 == 0 ? 1.0 : 0.7; /* bars */
        if (i + 2 < frames) {
            onset[i] += strength * (1.0 - frac);
            onset[i + 1] += strength * frac;
        }
        size_t off = (size_t)((t + period / 2.0) * fps); /* weaker off-beats */
        if (off < frames) {
            onset[off] += 0.25;
        }
    }
    struct cr_grid g;
    CHECK(cr_fit_grid(onset, frames, fps, seconds, bpm_lo, 190.0, &g));
    CHECK(NEAR(60.0 / g.period, bpm, 0.02));
    double d = fmod(g.phase - phase + 10.0 * period, period);
    d = d > period / 2.0 ? period - d : d;
    CHECK(d < 0.004);
    CHECK(g.contrast > 2.0);
    if (!NEAR(60.0 / g.period, bpm, 0.02) || d >= 0.004) {
        (void)fprintf(stderr, "bpm %.3f -> %.3f, phase %.4f -> %.4f\n", bpm, 60.0 / g.period, phase, g.phase);
    }
    free(onset);
}

static void test_fit_grid(void)
{
    fit_case(125.0, 0.067, 216.0, 70.0);
    fit_case(122.0, 0.31, 240.0, 70.0);
    fit_case(134.874, 0.0226, 340.0, 70.0);
    fit_case(96.0, 0.2, 120.0, 70.0);
    /* fast music is read at half speed unless the bounds say otherwise (as a listener may tap
     * every other beat): the lower bound is how the user settles it */
    fit_case(174.0, 0.11, 180.0, 120.0);
    double silence[512] = {0};
    struct cr_grid g;
    CHECK(!cr_fit_grid(silence, 512, 172.0, 3.0, 70, 190, &g));
    CHECK(!cr_fit_grid(silence, 10, 172.0, 0.05, 70, 190, &g));
}

/* A song of 100 beats (period 0.5 s, bars start on beat 1) and windows that say "the clip starts
 * 20.25 s into the song": the clip gets the song's beats, shifted, with their bar positions. */
static void test_sync_beats(void)
{
    static struct cr_song song;
    static double beats[100];
    for (int i = 0; i < 100; i++) {
        beats[i] = 0.1 + 0.5 * i;
    }
    song.beats = beats;
    song.count = 100;
    song.period = 0.5;
    song.duration = 50.2;
    song.bar_phase = 1;
    struct cr_window w[6];
    for (int i = 0; i < 6; i++) {
        w[i].t0 = 2.0 * i;
        w[i].t1 = 2.0 * i + 8.0;
        w[i].offset = 20.25;
        w[i].score = 0.8;
    }
    w[2].offset = 31.15; /* a window fooled by a repeat: a third of a beat off the others */
    w[4].score = 0.1;   /* a window with nothing recognisable */
    size_t n = 0;
    double share = 0.0;
    struct cr_clip_beat *b = cr_sync_beats(w, 6, &song, 18.0, &n, &share);
    CHECK(b != NULL && NEAR(share, 4.0 / 6.0, 1e-9));
    if (b != NULL) {
        /* song beats at 20.6, 21.1, ...: clip 0.35, 0.85, ... */
        CHECK(n == 36 && NEAR(b[0].t, 0.35, 1e-9) && NEAR(b[1].t, 0.85, 1e-9) && NEAR(b[n - 1].t, 17.85, 1e-9));
        /* song beat 41 is the one at 20.6 s; bars start on beats 1, 5, ...: (41 - 1) % 4 = 0 */
        CHECK(b[0].bar_pos == 0 && b[1].bar_pos == 1 && b[4].bar_pos == 0);
        for (size_t i = 1; i < n; i++) {
            CHECK(b[i].t > b[i - 1].t && b[i].bar_pos == (b[i - 1].bar_pos + 1) % 4);
        }
    }
    free(b);
    w[0].score = w[1].score = w[3].score = w[5].score = 0.1;
    b = cr_sync_beats(w, 6, &song, 18.0, &n, &share);
    CHECK(b == NULL && n == 0);
    /* a window that wraps the end of the song */
    struct cr_window wrap[2] = {{0.0, 8.0, 46.0, 0.9}, {2.0, 10.0, 46.0, 0.9}};
    b = cr_sync_beats(wrap, 2, &song, 10.0, &n, &share);
    CHECK(b != NULL && n > 15);
    bool past_end = false;
    for (size_t i = 0; b != NULL && i < n; i++) {
        past_end = past_end || b[i].t > 4.5; /* beats of the song's second play */
    }
    CHECK(past_end);
    free(b);
}

static void test_frame_measures(void)
{
    enum { W = 32, H = 18 };
    unsigned char flat[W * H];
    unsigned char checker[W * H];
    memset(flat, 100, sizeof flat);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            checker[y * W + x] = (unsigned char)((x + y) % 2 != 0 ? 200 : 0);
        }
    }
    float bright;
    float motion;
    float sharp;
    float thumb[CR_THUMB];
    cr_frame_measures(flat, NULL, W, H, &bright, &motion, &sharp, thumb);
    CHECK(NEAR(bright, 100.0 / 255.0, 1e-6) && motion == 0.0f && NEAR(sharp, 0.0, 1e-9));
    CHECK(NEAR(thumb[0], 100.0 / 255.0, 1e-6) && NEAR(thumb[CR_THUMB - 1], 100.0 / 255.0, 1e-6));
    cr_frame_measures(checker, flat, W, H, &bright, &motion, &sharp, thumb);
    CHECK(NEAR(bright, 100.0 / 255.0, 1e-6) && NEAR(motion, 100.0 / 255.0, 1e-6) && sharp > 1.0f);
    CHECK(NEAR(thumb[5], 100.0 / 255.0, 1e-6)); /* a 2x2 tile of the checker averages out */
}

/* -- planner ------------------------------------------------------------------------------- */

#define CLIPS 6

static struct cr_song song;
static struct cr_clip clips[CLIPS];
static struct cr_clipinfo info[CLIPS];

static void make_world(void)
{
    static double beats[240];
    static double energy[240];
    static double punch[240];
    static double low[240];
    static double full[240];
    static bool down[240];
    for (int i = 0; i < 240; i++) {
        beats[i] = 0.05 + 0.5 * i;
        energy[i] = i < 80 ? 0.2 : i < 160 ? 0.5 : 0.9;
        punch[i] = i % 4 == 0 ? 0.9 : 0.3;
        down[i] = i % 4 == 0;
        low[i] = full[i] = 0.5;
    }
    memset(&song, 0, sizeof song);
    (void)snprintf(song.path, sizeof song.path, "/music/song.mp3");
    song.duration = 120.0;
    song.period = 0.5;
    song.bpm = 120.0;
    song.count = 240;
    song.beats = beats;
    song.energy = energy;
    song.punch = punch;
    song.low = low;
    song.full = full;
    song.downbeat = down;
    song.bar_phase = 0;
    unsigned seed = 3;
    for (int c = 0; c < CLIPS; c++) {
        size_t n = 400 + 100 * (size_t)c; /* 40 to 90 seconds */
        memset(&clips[c], 0, sizeof clips[c]);
        memset(&info[c], 0, sizeof info[c]);
        (void)snprintf(clips[c].path, sizeof clips[c].path, "/rushes/clip%d.mts", c);
        clips[c].duration = (double)n / CR_CLIP_RATE;
        info[c].n = n;
        info[c].bright = calloc(n, sizeof(float));
        info[c].motion = calloc(n, sizeof(float));
        info[c].sharp = calloc(n, sizeof(float));
        info[c].color = calloc(n * 3, sizeof(float));
        info[c].thumb = calloc(n * CR_THUMB, sizeof(float));
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245u + 12345u;
            info[c].bright[i] = 0.4f;
            info[c].motion[i] = 0.02f + (float)((seed >> 16) & 0xff) / 4000.0f;
            info[c].sharp[i] = 0.001f + (float)((seed >> 8) & 0xff) / 100000.0f;
            for (size_t t = 0; t < CR_THUMB; t++) {
                info[c].thumb[i * CR_THUMB + t] = (float)((c * 37 + (int)t) % 10) / 10.0f;
            }
        }
        if (c < 3) { /* three clips in which the song is heard, 2 % slower than the edit's song */
            double ibi = 0.51;
            size_t nb = (size_t)((clips[c].duration - 1.0) / ibi);
            info[c].beats = calloc(nb, sizeof *info[c].beats);
            info[c].beat_count = nb;
            info[c].ibi = ibi;
            info[c].share = 0.9;
            (void)snprintf(info[c].ref, sizeof info[c].ref, "/music/other.mp3");
            for (size_t i = 0; i < nb; i++) {
                info[c].beats[i].t = 0.3 + ibi * (double)i;
                info[c].beats[i].bar_pos = (int)((i + (size_t)c) % 4);
            }
        }
    }
}

static void free_world(void)
{
    for (int c = 0; c < CLIPS; c++) {
        free(info[c].bright);
        free(info[c].motion);
        free(info[c].sharp);
        free(info[c].color);
        free(info[c].thumb);
        free(info[c].beats);
    }
}

static void test_plan(void)
{
    make_world();
    struct cr_plan_opts o = CR_PLAN_DEFAULTS;
    struct cr_plan a;
    struct cr_plan b;
    struct cr_plan_stats sa;
    struct cr_plan_stats sb;
    char err[CR_ERR] = "";
    o.seed = 11;
    o.length = 300.0; /* the song loops two and a half times */
    CHECK(cr_plan_make(&song, clips, info, CLIPS, &o, &a, &sa, err));
    CHECK(cr_plan_make(&song, clips, info, CLIPS, &o, &b, &sb, err));
    /* the same seed gives the same edit */
    CHECK(a.count == b.count && a.total_frames == b.total_frames);
    CHECK(memcmp(a.shots, b.shots, a.count * sizeof *a.shots) == 0);
    CHECK(a.count > 100 && a.fps == 50 && strcmp(a.song, "/music/song.mp3") == 0);
    CHECK(sa.synced_clips == 3 && sa.synced_shots > a.count / 3 && sa.shortest > 0.0 && sa.longest <= 8.5);
    long at = 0;
    size_t on_beat = 0;
    size_t reuse_after = 0;
    for (size_t i = 0; i < a.count; i++) {
        const struct cr_shot *s = &a.shots[i];
        /* shots follow each other without a gap, and stay inside the trimmed clip */
        CHECK(s->at == at && s->frames > 0 && s->clip < CLIPS);
        at += s->frames;
        double used = (double)s->frames / a.fps * s->speed;
        CHECK(s->start >= o.trim - 1e-6 && s->start + used <= clips[s->clip].duration - o.trim + 0.02);
        CHECK(s->sync == (s->speed != 1.0) || info[s->clip].beat_count == 0);
        if (s->sync) {
            CHECK(NEAR(s->speed, 1.02, 1e-9) && info[s->clip].beat_count > 0);
        }
        /* cuts are on beats (to a frame), on half beats, or a few frames after one (flash) */
        double beat = fmod((double)s->at / a.fps - 0.05 + 240.0, 0.5);
        beat = beat > 0.25 ? 0.5 - beat : beat;
        on_beat += beat <= 0.011 ? 1U : 0U;
        reuse_after += i > 0 && a.shots[i - 1].clip == s->clip ? 1U : 0U;
    }
    CHECK(at == a.total_frames && a.total_frames > 299 * 50 && a.total_frames <= 300 * 50);
    CHECK(on_beat > a.count * 85 / 100);
    CHECK(reuse_after == 0); /* never the same clip twice in a row (there are enough clips) */
    /* the loud last third of the song is cut faster than the quiet first third */
    size_t quiet = 0;
    size_t loud = 0;
    for (size_t i = 0; i < a.count; i++) {
        double t = fmod((double)a.shots[i].at / a.fps, 120.0);
        quiet += t < 40.0 ? 1U : 0U;
        loud += t >= 80.0 ? 1U : 0U;
    }
    CHECK(loud > quiet);
    /* another seed gives another edit */
    cr_plan_free(&b);
    o.seed = 12;
    CHECK(cr_plan_make(&song, clips, info, CLIPS, &o, &b, &sb, err));
    CHECK(a.count != b.count || memcmp(a.shots, b.shots, a.count * sizeof *a.shots) != 0);
    /* saved and read back */
    char path[] = "/tmp/cutroom-plan-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd >= 0) {
        struct cr_plan r;
        (void)close(fd);
        CHECK(cr_plan_save(&a, path, err) && cr_plan_load(path, &r, err));
        CHECK(r.count == a.count && r.fps == a.fps && r.total_frames == a.total_frames && r.seed == 11);
        for (size_t i = 0; i < a.count && i < r.count; i++) {
            CHECK(strcmp(r.clips[r.shots[i].clip], a.clips[a.shots[i].clip]) == 0);
            CHECK(r.shots[i].frames == a.shots[i].frames && r.shots[i].at == a.shots[i].at &&
                  NEAR(r.shots[i].start, a.shots[i].start, 1e-6) && r.shots[i].sync == a.shots[i].sync &&
                  NEAR(r.shots[i].speed, a.shots[i].speed, 1e-6));
        }
        cr_plan_free(&r);
        (void)unlink(path);
        CHECK(!cr_plan_load(path, &r, err));
    }
    cr_plan_free(&a);
    cr_plan_free(&b);
    /* without synced footage, and with nothing at all */
    o.p_sync = 0.0;
    CHECK(cr_plan_make(&song, clips, info, CLIPS, &o, &a, &sa, err) && sa.synced_shots == 0);
    cr_plan_free(&a);
    CHECK(!cr_plan_make(&song, clips, info, 0, &o, &a, &sa, err) && err[0] != '\0');
    free_world();
}

int main(void)
{
    test_fft();
    test_correlations();
    test_statistics();
    test_mel();
    test_fit_grid();
    test_sync_beats();
    test_frame_measures();
    test_plan();
    return check_result("test_signal");
}
