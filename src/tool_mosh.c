/* cutroom mosh: real datamosh by keyframe removal. Nothing is painted: a shot's keyframe is thrown
 * away from its MPEG-4 stream, so its motion frames move the pixels of the shot before it. */
#include <jansson.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bitstream.h"
#include "fxutil.h"
#include "media.h"
#include "tools.h"

#define MAX_WINDOW_SECONDS 20.0
#define MAX_WINDOW_BYTES ((size_t)3 << 30)

struct window {
    long a0;    /* first frame of the old shot (the lead-in) */
    long c;     /* the cut: first frame of the new shot */
    long b1;    /* one past the last frame of the new shot */
    struct cr_curve bloom; /* seconds after the cut : repeats of that motion frame; n == 0 = none */
    int q;
    long fade;
    double t;   /* the cut in seconds, to sort by */
};

static int cmp_window(const void *x, const void *y)
{
    const struct window *a = x;
    const struct window *b = y;
    return a->t < b->t ? -1 : a->t > b->t ? 1 : 0;
}

/* One window from its numbers (seconds); false with a reason. */
static bool make_window(struct window *w, double t, double dur, double pre, const struct cr_curve *bloom, int q,
                        long fade, double fps, char err[CR_ERR])
{
    memset(w, 0, sizeof *w);
    if (t < 0.0 || dur <= 0.0 || pre < 0.0 || q < 1 || q > 31 || fade < 0) {
        return CR_FAIL(err, "event at %g s: need t >= 0, dur > 0, pre >= 0, q 1..31, fade >= 0", t);
    }
    if (pre + dur > MAX_WINDOW_SECONDS) {
        return CR_FAIL(err, "event at %g s: a window of %.1f s is longer than the %.0f s limit (it is held in memory)",
                       t, pre + dur, MAX_WINDOW_SECONDS);
    }
    w->t = t;
    w->c = lround(t * fps);
    w->a0 = w->c - lround(pre * fps);
    if (w->a0 < 0) {
        w->a0 = 0;
    }
    w->b1 = w->c + lround(dur * fps);
    w->q = q;
    w->fade = fade;
    if (bloom != NULL) {
        w->bloom = *bloom;
    }
    if (w->c - w->a0 < 2) {
        return CR_FAIL(err, "event at %g s: the lead-in before the cut must cover at least 2 frames (raise --pre)", t);
    }
    if (w->b1 - w->c < 2) {
        return CR_FAIL(err, "event at %g s: dur must cover at least 2 frames", t);
    }
    return true;
}

static bool windows_from_json(const char *path, double fps, struct window **out, size_t *count, char err[CR_ERR])
{
    json_error_t je;
    json_t *root = json_load_file(path, 0, &je);
    if (!json_is_array(root) || json_array_size(root) == 0) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: expected a JSON list of events (%s)", path, je.text[0] != '\0' ? je.text : "empty");
    }
    size_t n = json_array_size(root);
    struct window *w = calloc(n, sizeof *w);
    if (w == NULL) {
        json_decref(root);
        return CR_FAIL(err, "out of memory");
    }
    for (size_t i = 0; i < n; i++) {
        json_t *e = json_array_get(root, i);
        json_t *jt = json_object_get(e, "t");
        json_t *jd = json_object_get(e, "dur");
        json_t *jp = json_object_get(e, "pre");
        json_t *jq = json_object_get(e, "q");
        json_t *jf = json_object_get(e, "fade");
        json_t *jb = json_object_get(e, "bloom");
        if (!json_is_number(jt) || !json_is_number(jd)) {
            free(w);
            json_decref(root);
            return CR_FAIL(err, "%.300s: event %zu needs numbers t and dur", path, i + 1);
        }
        struct cr_curve bloom;
        memset(&bloom, 0, sizeof bloom);
        size_t k;
        json_t *pair;
        json_array_foreach(jb, k, pair)
        {
            if (!json_is_array(pair) || json_array_size(pair) != 2 || bloom.n >= CR_CURVE_MAX) {
                free(w);
                json_decref(root);
                return CR_FAIL(err, "%.300s: event %zu: bloom is a list of [seconds, repeats]", path, i + 1);
            }
            bloom.t[bloom.n] = json_number_value(json_array_get(pair, 0));
            bloom.v[bloom.n] = json_number_value(json_array_get(pair, 1));
            bloom.n++;
        }
        if (!make_window(&w[i], json_number_value(jt), json_number_value(jd),
                         json_is_number(jp) ? json_number_value(jp) : 0.4, &bloom,
                         json_is_number(jq) ? (int)json_integer_value(jq) : 4,
                         json_is_number(jf) ? (long)json_number_value(jf) : 0, fps, err)) {
            free(w);
            json_decref(root);
            return false;
        }
    }
    json_decref(root);
    *out = w;
    *count = n;
    return true;
}

/* Encodes frames as an MPEG-4 part 2 elementary stream: one keyframe only, no B-frames, scene-cut
 * detection off, intra blocks made expensive so motion carries as long as it can. */
static bool encode_m4v(const uint8_t *frames, size_t count, size_t fb, int w, int h, const char *rate, int q,
                       const char *path, char err[CR_ERR])
{
    struct cr_argv a;
    struct cr_child c;
    char size[48];
    char qs[16];
    (void)snprintf(size, sizeof size, "%dx%d", w, h);
    (void)snprintf(qs, sizeof qs, "%d", q);
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-f", "rawvideo", "-pix_fmt", "bgr24", "-s", size, "-r", rate, "-i", "-", "-c:v", "mpeg4",
                 "-q:v", qs, "-g", "100000", "-bf", "0", "-sc_threshold", "1000000000", "-intra_penalty", "100000",
                 "-me_method", "epzs", "-me_range", "64", "-mbd", "0", "-threads", "2", "-pix_fmt", "yuv420p", "-f",
                 "m4v", path, (char *)NULL);
    bool ok = cr_spawn(&a, CR_PIPE_IN, &c, err);
    cr_argv_free(&a);
    if (!ok) {
        return false;
    }
    bool wrote = cr_write_full(c.in, frames, count * fb);
    bool exited = cr_finish(&c);
    if (!wrote || !exited) {
        return CR_FAIL(err, "the MPEG-4 encoder failed");
    }
    return true;
}

/* Mosh one window. frames holds the old shot (na frames) then the new shot (nb frames); out gets nb
 * frames: the new shot as it looks when its motion is carried by the old shot's last picture. */
static bool mosh_window(const uint8_t *frames, size_t na, size_t nb, int w, int h, const char *rate, double fps,
                        const struct cr_curve *bloom, int q, uint8_t *out, char err[CR_ERR])
{
    size_t fb = (size_t)w * (size_t)h * 3U;
    char dir[CR_PATH];
    char pa[CR_PATH];
    char pb[CR_PATH];
    char pm[CR_PATH];
    const char *tmp = getenv("TMPDIR");
    bool ok = false;
    char *da = NULL;
    char *db = NULL;
    size_t la = 0;
    size_t lb = 0;
    size_t *pick = NULL;
    uint8_t *mixed = NULL;
    uint8_t *decoded = NULL;
    struct cr_m4v sa = {0};
    struct cr_m4v sb = {0};
    (void)snprintf(dir, sizeof dir, "%s/cutroom-mosh.XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    if (mkdtemp(dir) == NULL) {
        return CR_FAIL(err, "cannot make a scratch directory");
    }
    if (!cr_join(pa, dir, "a.m4v") || !cr_join(pb, dir, "b.m4v") || !cr_join(pm, dir, "m.m4v")) {
        (void)rmdir(dir);
        return CR_FAIL(err, "scratch path too long");
    }
    if (!encode_m4v(frames, na, fb, w, h, rate, q, pa, err) ||
        !encode_m4v(frames + na * fb, nb, fb, w, h, rate, q, pb, err)) {
        goto cleanup;
    }
    da = cr_read_file(pa, &la, err);
    db = cr_read_file(pb, &lb, err);
    if (da == NULL || db == NULL) {
        goto cleanup;
    }
    if (!cr_m4v_split((const uint8_t *)da, la, &sa) || !cr_m4v_split((const uint8_t *)db, lb, &sb)) {
        (void)CR_FAIL(err, "the MPEG-4 encoder wrote no frames");
        goto cleanup;
    }
    struct cr_bloom bl[CR_CURVE_MAX];
    size_t nbl = 0;
    for (size_t i = 0; i < bloom->n; i++) {
        if (bloom->t[i] >= 0.0 && bloom->v[i] >= 0.0) {
            bl[nbl].at = (size_t)lround(bloom->t[i] * fps);
            bl[nbl].repeats = (size_t)lround(bloom->v[i]);
            nbl++;
        }
    }
    pick = malloc(nb * sizeof *pick);
    if (pick == NULL) {
        (void)CR_FAIL(err, "out of memory");
        goto cleanup;
    }
    if (cr_m4v_motion_plan(&sb, bl, nbl, nb, pick) == 0) {
        (void)CR_FAIL(err, "the new shot has no motion frames to carry (only a keyframe)");
        goto cleanup;
    }
    size_t ml = 0;
    mixed = cr_m4v_splice(&sa, &sb, pick, nb, &ml);
    if (mixed == NULL || !cr_write_file(pm, mixed, ml, err)) {
        if (mixed == NULL) {
            (void)CR_FAIL(err, "out of memory");
        }
        goto cleanup;
    }
    /* decode the spliced stream; its pictures are the old shot, then the old shot carried by the new motion */
    {
        struct cr_argv a;
        struct cr_child c;
        size_t cap = (na + nb + 2) * fb;
        size_t got = 0;
        decoded = malloc(cap);
        if (decoded == NULL) {
            (void)CR_FAIL(err, "out of memory");
            goto cleanup;
        }
        cr_argv_init(&a);
        fx_ffmpeg_argv(&a);
        cr_argv_adds(&a, "-f", "m4v", "-r", rate, "-i", pm, "-fps_mode", "passthrough", "-f", "rawvideo", "-pix_fmt",
                     "bgr24", "-", (char *)NULL);
        bool started = cr_spawn(&a, CR_PIPE_OUT, &c, err);
        cr_argv_free(&a);
        if (!started) {
            goto cleanup;
        }
        while (got < cap) {
            ssize_t n = read(c.out, decoded + got, cap - got);
            if (n <= 0) {
                break;
            }
            got += (size_t)n;
        }
        (void)cr_finish(&c);
        size_t m = got / fb;
        if (m == 0) {
            (void)CR_FAIL(err, "the spliced stream did not decode");
            goto cleanup;
        }
        for (size_t k = 0; k < nb; k++) {
            size_t idx = m > nb ? m - nb + k : 0;
            if (idx >= m) {
                idx = m - 1;
            }
            memcpy(out + k * fb, decoded + idx * fb, fb);
        }
    }
    ok = true;
cleanup:
    free(decoded);
    free(mixed);
    free(pick);
    cr_m4v_free(&sa);
    cr_m4v_free(&sb);
    free(da);
    free(db);
    (void)unlink(pa);
    (void)unlink(pb);
    (void)unlink(pm);
    (void)rmdir(dir);
    return ok;
}

/* Blends the last `fade` frames of the mosh back to the clean picture. */
static void fade_back(uint8_t *mosh, const uint8_t *clean, size_t nb, size_t fb, long fade)
{
    size_t f = (size_t)fade < nb ? (size_t)fade : nb;
    for (size_t k = 0; k < f; k++) {
        double u = (double)(k + 1) / (double)(f + 1);
        size_t j = nb - f + k;
        for (size_t x = 0; x < fb; x++) {
            mosh[j * fb + x] = (uint8_t)((double)mosh[j * fb + x] * (1.0 - u) + (double)clean[j * fb + x] * u);
        }
    }
}

/* The film `in` to `out`. one_cut: the single cut comes from at / dur (two-video mode, or --at). */
static int mosh_film(const struct cr_args *args, const char *in, const char *out, bool one_cut, double at, double dur)
{
    char err[CR_ERR] = "";
    char part[CR_PATH];
    char rate[64];
    double fps = 0.0;
    struct cr_probe p;
    if (!cr_probe(in, &p, err)) {
        return fx_error("%s", err);
    }
    if (p.width <= 0 || !fx_probe_rate(in, rate, &fps)) {
        return fx_error("%.300s has no video stream with a frame rate", in);
    }
    if (p.width % 2 != 0 || p.height % 2 != 0) {
        return fx_error("the picture is %dx%d: an odd size cannot be encoded, scale it first", p.width, p.height);
    }
    struct window *win = NULL;
    size_t nwin = 0;
    if (cr_arg_given(args, "events")) {
        if (!windows_from_json(cr_arg(args, "events"), fps, &win, &nwin, err)) {
            return fx_error("%s", err);
        }
    } else if (one_cut) {
        struct cr_curve bloom;
        memset(&bloom, 0, sizeof bloom);
        if (cr_arg_given(args, "bloom") && !cr_curve_parse(cr_arg(args, "bloom"), &bloom, err)) {
            return fx_error("%s", err);
        }
        win = calloc(1, sizeof *win);
        if (win == NULL) {
            return fx_error("out of memory");
        }
        if (!make_window(win, at, dur, cr_arg_num(args, "pre"), &bloom,
                         (int)cr_arg_int(args, "q"), cr_arg_int(args, "fade"), fps, err)) {
            free(win);
            return fx_error("%s", err);
        }
        nwin = 1;
    } else {
        return fx_error("say where to mosh: --then SECOND_VIDEO (mosh into another video), --at SECONDS (a cut "
                        "inside this one), or --events FILE.json");
    }
    qsort(win, nwin, sizeof *win, cmp_window);
    size_t fb = (size_t)p.width * (size_t)p.height * 3U;
    for (size_t i = 0; i < nwin; i++) {
        if (i > 0 && win[i].a0 < win[i - 1].b1) {
            double t0 = win[i - 1].t;
            double t1 = win[i].t;
            free(win);
            return fx_error("the windows at %g s and %g s overlap: shorten --pre or --dur", t0, t1);
        }
        if ((size_t)(win[i].b1 - win[i].a0) * fb * 2U > MAX_WINDOW_BYTES) {
            double t0 = win[i].t;
            free(win);
            return fx_error("the window at %g s needs more than %zu MB at %dx%d: shorten it", t0,
                            MAX_WINDOW_BYTES >> 20, p.width, p.height);
        }
    }
    if (!fx_part_name(out, part)) {
        free(win);
        return fx_error("path too long");
    }
    char size[48];
    char crf[16];
    (void)snprintf(size, sizeof size, "%dx%d", p.width, p.height);
    (void)snprintf(crf, sizeof crf, "%ld", cr_arg_int(args, "crf"));
    struct cr_argv da;
    struct cr_argv ea;
    struct cr_child dec;
    struct cr_child enc;
    cr_argv_init(&da);
    fx_ffmpeg_argv(&da);
    cr_argv_adds(&da, "-i", in, "-map", "0:v:0", "-f", "rawvideo", "-pix_fmt", "bgr24", "-", (char *)NULL);
    cr_argv_init(&ea);
    fx_ffmpeg_argv(&ea);
    cr_argv_adds(&ea, "-y", "-f", "rawvideo", "-pix_fmt", "bgr24", "-s", size, "-r", rate, "-i", "-", "-i", in, "-map",
                 "0:v", "-map", "1:a?", "-c:v", "libx264", "-preset", "medium", "-crf", crf, "-pix_fmt", "yuv420p",
                 "-c:a", "copy", part, (char *)NULL);
    (void)fflush(stdout);
    bool started = cr_spawn(&da, CR_PIPE_OUT, &dec, err);
    cr_argv_free(&da);
    if (started) {
        started = cr_spawn(&ea, CR_PIPE_IN, &enc, err);
        if (!started) {
            (void)close(dec.out);
            dec.out = -1;
            (void)cr_finish(&dec);
        }
    }
    cr_argv_free(&ea);
    if (!started) {
        free(win);
        return fx_error("%s", err);
    }
    uint8_t *frame = malloc(fb);
    uint8_t *buf = NULL;
    size_t bufcap = 0;
    for (size_t i = 0; i < nwin; i++) {
        size_t n = (size_t)(win[i].b1 - win[i].a0);
        bufcap = n > bufcap ? n : bufcap;
    }
    buf = malloc(bufcap * fb);
    uint8_t *mosh = malloc(bufcap * fb);
    int status = 0;
    if (frame == NULL || buf == NULL || mosh == NULL) {
        status = fx_error("out of memory");
    }
    size_t total = p.frames > 0 ? (size_t)p.frames : (size_t)(p.duration * fps);
    size_t wi = 0;
    size_t held = 0;
    long i = 0;
    while (status == 0 && cr_read_full(dec.out, frame, fb)) {
        if (wi < nwin && win[wi].a0 <= i && i < win[wi].b1) {
            memcpy(buf + held * fb, frame, fb);
            held++;
            if (i == win[wi].b1 - 1) {
                size_t na = (size_t)(win[wi].c - win[wi].a0);
                size_t nb = held - na;
                if (!mosh_window(buf, na, nb, p.width, p.height, rate, fps, &win[wi].bloom, win[wi].q, mosh, err)) {
                    status = fx_error("window at %g s: %s", win[wi].t, err);
                    break;
                }
                fade_back(mosh, buf + na * fb, nb, fb, win[wi].fade);
                if (!cr_write_full(enc.in, buf, na * fb) || !cr_write_full(enc.in, mosh, nb * fb)) {
                    status = fx_error("the encoder stopped");
                    break;
                }
                (void)printf("moshed the cut at %.2f s: %zu frames of the new shot\n", win[wi].t, nb);
                held = 0;
                wi++;
            }
        } else if (!cr_write_full(enc.in, frame, fb)) {
            status = fx_error("the encoder stopped");
            break;
        }
        i++;
        if (i % 30 == 0) {
            cr_progress((size_t)i, total);
        }
    }
    cr_progress_end();
    if (status == 0 && held > 0) {
        (void)printf("warning: the film ends inside the last window: its %zu frames are copied unchanged\n", held);
        if (!cr_write_full(enc.in, buf, held * fb)) {
            status = fx_error("the encoder stopped");
        }
        wi = wi < nwin ? wi : nwin - 1;
    }
    (void)close(dec.out);
    dec.out = -1;
    (void)cr_finish(&dec);
    bool enc_ok = cr_finish(&enc);
    free(frame);
    free(buf);
    free(mosh);
    free(win);
    if (status == 0 && !enc_ok) {
        status = fx_error("the final encode failed");
    }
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

/* Two-video mode: writes `first` followed by `second` (fitted to the first one's size and frame rate)
 * as one film, the first cut to exactly `frames` frames so the cut's place is known. */
static bool join_films(const char *first, const char *second, const struct cr_probe *pa, const struct cr_probe *pb,
                       const char *rate, long frames, double fps, const char *joined, char err[CR_ERR])
{
    struct cr_argv a;
    char graph[1024];
    bool sound = pa->has_audio && pb->has_audio;
    int n = snprintf(graph, sizeof graph,
                     "[0:v]fps=%s,trim=end_frame=%ld,setpts=PTS-STARTPTS,setsar=1[a];"
                     "[1:v]fps=%s,scale=%d:%d:force_original_aspect_ratio=decrease,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,"
                     "setsar=1,setpts=PTS-STARTPTS[b];[a][b]concat=n=2:v=1:a=0[v]",
                     rate, frames, rate, pa->width, pa->height, pa->width, pa->height);
    if (sound && n > 0 && (size_t)n < sizeof graph) {
        n += snprintf(graph + n, sizeof graph - (size_t)n,
                      ";[0:a]atrim=end=%.6f,asetpts=PTS-STARTPTS,aresample=48000[x];"
                      "[1:a]asetpts=PTS-STARTPTS,aresample=48000[y];[x][y]concat=n=2:v=0:a=1[s]",
                      (double)frames / fps);
    }
    if (n <= 0 || (size_t)n >= sizeof graph) {
        return CR_FAIL(err, "filter text too long");
    }
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-i", first, "-i", second, "-filter_complex", graph, "-map", "[v]", (char *)NULL);
    if (sound) {
        cr_argv_adds(&a, "-map", "[s]", "-c:a", "aac", "-b:a", "256k", (char *)NULL);
    }
    cr_argv_adds(&a, "-c:v", "libx264", "-preset", "veryfast", "-crf", "10", "-pix_fmt", "yuv420p", joined,
                 (char *)NULL);
    bool ok = cr_run(&a, NULL, NULL, true, err);
    cr_argv_free(&a);
    return ok;
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char in[CR_PATH];
    char out[CR_PATH];
    (void)signal(SIGPIPE, SIG_IGN);
    cr_expand(cr_arg(args, "in"), in);
    cr_expand(cr_arg(args, "out"), out);
    if (!cr_arg_given(args, "then")) {
        return mosh_film(args, in, out, cr_arg_given(args, "at"), cr_arg_num(args, "at"), cr_arg_num(args, "dur"));
    }
    if (cr_arg_given(args, "at") || cr_arg_given(args, "events")) {
        return fx_error("--then makes its own cut where the second video starts: leave --at and --events out");
    }
    char second[CR_PATH];
    char joined[CR_PATH];
    char rate[64];
    double fps = 0.0;
    struct cr_probe pa;
    struct cr_probe pb;
    cr_expand(cr_arg(args, "then"), second);
    if (!cr_probe(in, &pa, err) || !cr_probe(second, &pb, err)) {
        return fx_error("%s", err);
    }
    if (pa.width <= 0 || pb.width <= 0 || !fx_probe_rate(in, rate, &fps) || fps <= 0.0) {
        return fx_error("both videos need a picture with a frame rate");
    }
    long frames = (long)(pa.duration * fps) - 1;
    if (frames < 4) {
        return fx_error("%.300s is too short to mosh from", in);
    }
    int n = snprintf(joined, sizeof joined, "%s.join.mkv", out);
    if (n <= 0 || (size_t)n >= sizeof joined) {
        return fx_error("path too long");
    }
    (void)printf("joining the two videos (%dx%d, %s fps)\n", pa.width, pa.height, rate);
    (void)fflush(stdout);
    if (!join_films(in, second, &pa, &pb, rate, frames, fps, joined, err)) {
        (void)unlink(joined);
        return fx_error("cannot join the two videos: %s", err);
    }
    /* without --dur the whole second video is moshed, as far as one window may reach */
    double pre = cr_arg_num(args, "pre");
    double dur = cr_arg_num(args, "dur");
    if (!cr_arg_given(args, "dur")) {
        double most = MAX_WINDOW_SECONDS - pre - 0.5;
        double fits = (double)(MAX_WINDOW_BYTES / 2U / ((size_t)pa.width * (size_t)pa.height * 3U)) / fps - pre - 0.5;
        dur = pb.duration - 2.0 / fps;
        dur = dur > most ? most : dur;
        dur = dur > fits ? fits : dur;
        if (dur < pb.duration - 0.5) {
            (void)printf("the second video is %.1f s: its first %.1f s are moshed (what one window can hold)\n",
                         pb.duration, dur);
        }
    }
    int status = mosh_film(args, joined, out, true, (double)frames / fps, dur);
    (void)unlink(joined);
    return status;
}

static const struct cr_param params[] = {
    {"in", CR_K_FILE_IN, true, true, NULL, NULL, "the video (with --then: the first one, whose picture is kept)"},
    {"out", CR_K_FILE_OUT, true, true, NULL, NULL, "the new file to write (never one of your videos)"},
    {"then", CR_K_FILE_IN, false, false, NULL, NULL,
     "a second video: it follows the first, and its motion moves the first one's last picture"},
    {"events", CR_K_FILE_IN, false, false, NULL, NULL,
     "JSON list of {t, dur, pre, bloom: [[s, repeats], ...], q, fade}; or give one cut with --at"},
    {"at", CR_K_FLOAT, false, false, NULL, NULL, "one cut: its time in seconds (the new shot starts here)"},
    {"dur", CR_K_FLOAT, false, false, "1", NULL,
     "one cut: seconds of the new shot that are moshed (with --then and no --dur: all of the second video)"},
    {"pre", CR_K_FLOAT, false, false, "0.4", NULL, "one cut: seconds of the old shot kept before the cut"},
    {"bloom", CR_K_TEXT, false, false, NULL, NULL,
     "one cut: motion frames held again, \"seconds after the cut:repeats,...\" (the picture keeps flowing)"},
    {"q", CR_K_INT, false, false, "4", NULL, "MPEG-4 quality of the two streams (1 best .. 31 worst)"},
    {"fade", CR_K_INT, false, false, "0", NULL, "one cut: frames at the end blended back to the clean picture"},
    {"crf", CR_K_INT, false, false, "17", NULL, "x264 quality of the final file"},
};

const struct cr_tool cr_tool_mosh = {
    .name = "mosh",
    .group = "Effects",
    .summary = "Datamosh: a shot's keyframe is dropped, so its motion moves the picture before it",
    .details = "Two videos: mosh FIRST.mp4 OUT.mp4 --then SECOND.mp4 (the second is fitted to the first one's size).\n"
               "One video with cuts inside: --at SECONDS for one cut, or --events FILE.json for several.\n"
               "Both shots of a window are encoded as MPEG-4 part 2 streams; the new shot's keyframe is dropped\n"
               "and its motion frames are appended to the old shot's stream, then everything is decoded. The\n"
               "frame rate and size come from the film; only the listed windows are rewritten, the rest and\n"
               "the sound are passed through. A window (lead-in + new shot) is held in memory: at most 20 s.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = "6G",
    .run = run,
};
