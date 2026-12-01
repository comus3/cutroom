/* cutroom rot: the film goes through a bad stream. Nothing is painted: what shows is what real
 * codecs do when they are starved of bits and when a few bytes of their data are lost. */
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bitstream.h"
#include "fxutil.h"
#include "media.h"
#include "tools.h"

/* The stage-1 bit budget: a fixed share of a bit per pixel, so it suits any picture size. */
#define BITS_PER_PIXEL 0.18

static bool run_ffmpeg(struct cr_argv *a, char err[CR_ERR])
{
    bool ok = cr_run(a, NULL, NULL, false, err);
    cr_argv_free(a);
    return ok;
}

/* Stage 1 runs on one thread on purpose: x264 with a bitrate limit and several frame threads does not
 * give the same stream twice, and the same seed must give the same film.
 * Stage 1: one H.264 encode of the bad part whose bitrate is cut in dips through x264 zones.
 * Stage 2: that stream as MPEG-4 with keyframes at irregular moments. */
static bool make_streams(const char *in, double t_on, int w, int h, double fps, const struct fx_rot_plan *plan,
                         const char *ts, const char *m4v, char err[CR_ERR])
{
    struct cr_argv a;
    char start[32];
    char rate[32];
    char maxrate[32];
    char bufsize[32];
    char params[64 + 48 * 4096];
    double bits = (double)w * (double)h * fps * BITS_PER_PIXEL;
    if (bits < 200000.0) {
        bits = 200000.0;
    }
    (void)snprintf(start, sizeof start, "%.3f", t_on);
    (void)snprintf(rate, sizeof rate, "%.0f", bits);
    (void)snprintf(maxrate, sizeof maxrate, "%.0f", bits * 1.2);
    (void)snprintf(bufsize, sizeof bufsize, "%.0f", bits * 0.3);
    int pw = snprintf(params, sizeof params, "no-deblock=1:aq-mode=0%s%s", plan->zones[0] != '\0' ? ":zones=" : "",
                      plan->zones);
    if (pw < 0 || (size_t)pw >= sizeof params) {
        return CR_FAIL(err, "too many bitrate dips for the zones option: shorten the film part or lower the level");
    }
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-ss", start, "-i", in, "-an", "-c:v", "libx264", "-preset", "veryfast", "-b:v", rate,
                 "-maxrate", maxrate, "-bufsize", bufsize, "-threads", "1", "-g", "600", "-bf", "0", "-x264-params", params, "-f",
                 "mpegts", ts, (char *)NULL);
    if (!run_ffmpeg(&a, err)) {
        return CR_FAIL(err, "the starved H.264 encode failed");
    }
    char *keys = fx_rot_keys_text(plan);
    if (keys == NULL) {
        return CR_FAIL(err, "out of memory");
    }
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-i", ts, "-c:v", "mpeg4", "-threads", "1", "-q:v", "2", "-g", "100000", "-bf", "0",
                 "-force_key_frames",
                 keys, "-f", "m4v", m4v, (char *)NULL);
    free(keys);
    if (!run_ffmpeg(&a, err)) {
        return CR_FAIL(err, "the MPEG-4 encode failed");
    }
    return true;
}

/* Flips bytes inside some motion frames of the stream in the file. Returns how many frames were hit,
 * or -1 on an error. */
static long damage_stream(struct cr_rng *rng, const char *m4v, const struct cr_curve *level, double starve_from,
                          double fps, char err[CR_ERR])
{
    size_t len = 0;
    char *data = cr_read_file(m4v, &len, err);
    struct cr_m4v s;
    long hits = 0;
    if (data == NULL) {
        return -1;
    }
    if (!cr_m4v_split((const uint8_t *)data, len, &s)) {
        free(data);
        (void)CR_FAIL(err, "the MPEG-4 stream has no frames");
        return -1;
    }
    for (size_t k = 0; k < s.count; k++) {
        double t = (double)k / fps;
        bool starved = starve_from >= 0.0 && t >= starve_from;
        if (fx_rot_damage(rng, (uint8_t *)data + s.vop[k].off, s.vop[k].len, s.vop[k].type,
                          cr_curve_at(level, t), starved) > 0) {
            hits++;
        }
    }
    cr_m4v_free(&s);
    bool ok = cr_write_file(m4v, data, len, err);
    free(data);
    return ok ? hits : -1;
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char in[CR_PATH];
    char out[CR_PATH];
    char part[CR_PATH];
    char rate[64];
    char dir[CR_PATH];
    char ts[CR_PATH];
    char m4v[CR_PATH];
    double fps = 0.0;
    struct cr_probe p;
    struct cr_curve level;
    (void)signal(SIGPIPE, SIG_IGN);
    cr_expand(cr_arg(args, "in"), in);
    cr_expand(cr_arg(args, "out"), out);
    double from = cr_arg_num(args, "from");
    double starve = cr_arg_given(args, "starve-from") ? cr_arg_num(args, "starve-from") : -1.0;
    if (!cr_curve_parse(cr_arg(args, "level"), &level, err)) {
        return fx_error("--level: %s", err);
    }
    if (!cr_probe(in, &p, err)) {
        return fx_error("%s", err);
    }
    if (p.width <= 0 || !fx_probe_rate(in, rate, &fps)) {
        return fx_error("%.300s has no video stream with a frame rate", in);
    }
    if (p.width % 2 != 0 || p.height % 2 != 0) {
        return fx_error("the picture is %dx%d: an odd size cannot be encoded, scale it first", p.width, p.height);
    }
    if (from < 0.0 || from >= p.duration - 0.5) {
        return fx_error("--from %g is outside the film (%.2f s long)", from, p.duration);
    }
    size_t i_on = (size_t)lround(from * fps);
    size_t all = (size_t)lround(p.duration * fps);
    if (all <= i_on + 2) {
        return fx_error("less than 3 frames after --from");
    }
    size_t n_tail = all - i_on;
    struct cr_rng rng;
    struct fx_rot_plan plan;
    cr_rng_seed(&rng, (uint64_t)cr_arg_int(args, "seed"));
    if (!fx_rot_plan_make(&rng, &level, starve, fps, n_tail, &plan)) {
        return fx_error("out of memory");
    }
    size_t dipped = 0;
    for (size_t i = 0; i < n_tail; i++) {
        dipped += plan.mult[i] < 0.999F ? 1U : 0U;
    }
    (void)printf("bad stream from %.2f s: %zu frames, %zu dips, %zu keyframes forced, %.0f%% of the time starved\n",
                 from, n_tail, plan.dips, plan.key_count, 100.0 * (double)dipped / (double)n_tail);
    if (!fx_part_name(out, part)) {
        fx_rot_plan_free(&plan);
        return fx_error("path too long");
    }
    const char *tmp = getenv("TMPDIR");
    (void)snprintf(dir, sizeof dir, "%s/cutroom-rot.XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(dir) == NULL) {
        fx_rot_plan_free(&plan);
        return fx_error("cannot make a scratch directory");
    }
    int status = 0;
    struct cr_child dec = {-1, -1, -1};
    struct cr_child bad = {-1, -1, -1};
    struct cr_child enc = {-1, -1, -1};
    uint8_t *frame = NULL;
    uint8_t *last = NULL;
    uint8_t *got = NULL;
    size_t fb = (size_t)p.width * (size_t)p.height * 3U;
    if (!cr_join(ts, dir, "a.ts") || !cr_join(m4v, dir, "b.m4v")) {
        status = fx_error("scratch path too long");
        goto cleanup;
    }
    (void)fflush(stdout);
    if (!make_streams(in, from, p.width, p.height, fps, &plan, ts, m4v, err)) {
        status = fx_error("%s", err);
        goto cleanup;
    }
    long hits = damage_stream(&rng, m4v, &level, starve, fps, err);
    if (hits < 0) {
        status = fx_error("%s", err);
        goto cleanup;
    }
    (void)printf("%ld motion frames hit\n", hits);
    {
        struct cr_argv a;
        char size[48];
        char crf[16];
        (void)snprintf(size, sizeof size, "%dx%d", p.width, p.height);
        (void)snprintf(crf, sizeof crf, "%ld", cr_arg_int(args, "crf"));
        cr_argv_init(&a);
        cr_argv_adds(&a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "quiet", "-err_detect", "ignore_err", "-ec",
                     "guess_mvs+deblock", "-threads", "1", "-f", "m4v", "-r", rate, "-i", m4v, "-fps_mode", "passthrough", "-f",
                     "rawvideo", "-pix_fmt", "bgr24", "-", (char *)NULL);
        bool ok = cr_spawn(&a, CR_PIPE_OUT, &bad, err);
        cr_argv_free(&a);
        if (ok) {
            cr_argv_init(&a);
            fx_ffmpeg_argv(&a);
            cr_argv_adds(&a, "-i", in, "-map", "0:v:0", "-f", "rawvideo", "-pix_fmt", "bgr24", "-", (char *)NULL);
            ok = cr_spawn(&a, CR_PIPE_OUT, &dec, err);
            cr_argv_free(&a);
        }
        if (ok) {
            cr_argv_init(&a);
            fx_ffmpeg_argv(&a);
            cr_argv_adds(&a, "-y", "-f", "rawvideo", "-pix_fmt", "bgr24", "-s", size, "-r", rate, "-i", "-", "-i", in,
                         "-map", "0:v", "-map", "1:a?", "-c:v", "libx264", "-preset", "medium", "-crf", crf,
                         "-pix_fmt", "yuv420p", "-c:a", "copy", part, (char *)NULL);
            ok = cr_spawn(&a, CR_PIPE_IN, &enc, err);
            cr_argv_free(&a);
        }
        if (!ok) {
            status = fx_error("%s", err);
            goto cleanup;
        }
    }
    frame = malloc(fb);
    last = malloc(fb);
    got = malloc(fb);
    if (frame == NULL || last == NULL || got == NULL) {
        status = fx_error("out of memory");
        goto cleanup;
    }
    bool have_last = false;
    size_t decoded = 0;
    size_t i = 0;
    while (cr_read_full(dec.out, frame, fb)) {
        const uint8_t *show = frame;
        if (i >= i_on) {
            if (cr_read_full(bad.out, got, fb)) {
                memcpy(last, got, fb);
                have_last = true;
                decoded++;
            }
            /* a frame the damaged stream lost: the previous picture stays, a real freeze */
            if (have_last && cr_curve_at(&level, (double)(i - i_on) / fps) > 0.001) {
                show = last;
            }
        }
        if (!cr_write_full(enc.in, show, fb)) {
            status = fx_error("the encoder stopped");
            break;
        }
        i++;
        if (i % 30 == 0) {
            cr_progress(i, all);
        }
    }
    cr_progress_end();
    (void)printf("%zu of %zu frames of the bad stream decoded\n", decoded, n_tail);
cleanup:
    for (struct cr_child *c = &dec; c != NULL; c = c == &dec ? &bad : NULL) {
        if (c->pid > 0) {
            (void)kill(c->pid, SIGTERM);
            (void)cr_finish(c);
        }
    }
    if (enc.pid > 0 && !cr_finish(&enc) && status == 0) {
        status = fx_error("the final encode failed");
    }
    free(frame);
    free(last);
    free(got);
    (void)unlink(ts);
    (void)unlink(m4v);
    (void)rmdir(dir);
    fx_rot_plan_free(&plan);
    if (status == 0 && rename(part, out) != 0) {
        status = fx_error("cannot write %.300s", out);
    }
    if (status != 0) {
        (void)unlink(part);
        return status;
    }
    (void)printf("done %s\n", out);
    return 0;
}

static const struct cr_param params[] = {
    {"in", CR_K_FILE_IN, true, true, NULL, NULL, "the film"},
    {"out", CR_K_FILE_OUT, true, true, NULL, NULL, "the film with the rot"},
    {"from", CR_K_FLOAT, false, false, "0", NULL, "where the bad stream starts, in seconds"},
    {"level", CR_K_TEXT, false, false, "0:0.1,60:0.5", NULL,
     "how bad the stream is over time, \"seconds:level,...\" (0 clean, 1 worst); seconds count from --from"},
    {"starve-from", CR_K_FLOAT, false, false, NULL, NULL,
     "seconds after --from from which the stream is starved all the time, not only in dips (default: never)"},
    {"seed", CR_K_INT, false, false, "17", NULL, "random seed: the same seed gives the same rot"},
    {"crf", CR_K_INT, false, false, "17", NULL, "x264 quality of the final file"},
};

const struct cr_tool cr_tool_rot = {
    .name = "rot",
    .group = "Effects",
    .summary = "Let the film go through a bad stream: starved bitrate and lost bytes, as real codecs show them",
    .details = "1. The film goes through one H.264 encode whose bitrate is cut in dips (x264 zones): where the\n"
               "encoder runs out of bits the picture goes soft and blocky, more in busy areas than calm ones.\n"
               "2. That stream is re-encoded as MPEG-4 with keyframes at irregular moments and a few bytes inside\n"
               "some motion frames are flipped; the decoder conceals the damage as it can (smears, displaced\n"
               "blocks) until the next keyframe. A frame it loses repeats the previous picture. Nothing is painted.\n"
               "The dips and hits get more frequent and deeper as --level rises.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = "8G",
    .run = run,
};
