/* cutroom intra: all-intra copies in place, so reverse and random playback cost one decode a frame.
 * The mark is the stream comment "intra"; mp4 and mov files do not keep stream comments, so the video
 * handler name carries the same word there. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fxutil.h"
#include "media.h"
#include "tools.h"

#define HOLD_EXT "mp4,mov,mkv,m4v"

struct job {
    char src[CR_PATH];
    char tmp[CR_PATH];
};

struct state {
    struct job *jobs;
    bool *ok;
    size_t count;
    size_t finished;
};

static void on_done(void *ctx, size_t i, bool ok)
{
    struct state *s = ctx;
    s->ok[i] = ok;
    s->finished++;
    cr_progress(s->finished, s->count);
}

/* The new file must be the same film: same frame count where the container says one, same length. */
static bool same_film(const char *a, const char *b, char err[CR_ERR])
{
    struct cr_probe pa;
    struct cr_probe pb;
    if (!cr_probe(a, &pa, err) || !cr_probe(b, &pb, err)) {
        return false;
    }
    if (pa.frames > 0 && pb.frames > 0 && pa.frames != pb.frames) {
        return CR_FAIL(err, "frame count changed (%ld -> %ld)", pa.frames, pb.frames);
    }
    if (fabs(pa.duration - pb.duration) > 0.1) {
        return CR_FAIL(err, "duration changed (%.2f s -> %.2f s)", pa.duration, pb.duration);
    }
    return true;
}

static bool add_job(struct state *st, struct cr_argv *cmds, const char *path, long crf, size_t *marked)
{
    char mark[64];
    struct job *j = &st->jobs[st->count];
    const char *dot = strrchr(path, '.');
    if (strstr(path, ".part.") != NULL || strstr(path, ".intra.") != NULL) {
        return true;
    }
    if (dot == NULL || !fx_ext_in(path, HOLD_EXT)) {
        (void)fprintf(stderr, "skipping %s: the marker needs an mp4, mov, mkv or m4v file\n", cr_basename(path));
        return true;
    }
    if ((fx_probe_video(path, "stream_tags=comment", mark) && strcmp(mark, "intra") == 0) ||
        (fx_probe_video(path, "stream_tags=handler_name", mark) && strcmp(mark, "intra") == 0)) {
        (*marked)++;
        return true;
    }
    int w = snprintf(j->tmp, sizeof j->tmp, "%.*s.intra%s", (int)(dot - path), path, dot);
    if (w <= 0 || (size_t)w >= sizeof j->tmp) {
        (void)fprintf(stderr, "skipping %s: path too long\n", cr_basename(path));
        return true;
    }
    (void)snprintf(j->src, sizeof j->src, "%s", path);
    struct cr_argv *a = &cmds[st->count];
    cr_argv_init(a);
    fx_ffmpeg_argv(a);
    cr_argv_adds(a, "-y", "-i", j->src, "-map", "0:v:0", "-map", "0:a?", "-c:v", "libx264", "-preset", "veryfast",
                 "-crf", (char *)NULL);
    cr_argv_addf(a, "%ld", crf);
    cr_argv_adds(a, "-g", "1", "-pix_fmt", "yuv420p", "-metadata:s:v:0", "comment=intra", "-metadata:s:v:0",
                 "handler_name=intra", "-c:a", "copy", j->tmp,
                 (char *)NULL);
    st->count++;
    return true;
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char src[CR_PATH];
    cr_expand(cr_arg(args, "target"), src);
    long crf = cr_arg_int(args, "crf");
    long jobs = cr_arg_int(args, "jobs");
    if (crf < 0 || crf > 51 || jobs < 1) {
        return fx_error("crf must be 0..51 and jobs at least 1");
    }
    struct fx_names names = {NULL, 0};
    char dir[CR_PATH];
    bool is_dir = fx_is_dir(src);
    if (is_dir) {
        snprintf(dir, sizeof dir, "%s", src);
        if (!fx_list_dir(src, HOLD_EXT, &names, err)) {
            return fx_error("%s", err);
        }
    } else {
        names.name = calloc(1, sizeof *names.name);
        if (names.name == NULL) {
            return fx_error("out of memory");
        }
        names.count = 1;
        cr_dirname(src, dir);
        (void)snprintf(names.name[0], sizeof names.name[0], "%s", cr_basename(src));
    }
    size_t n = names.count > 0 ? names.count : 1;
    struct state st = {calloc(n, sizeof *st.jobs), calloc(n, sizeof *st.ok), 0, 0};
    struct cr_argv *cmds = calloc(n, sizeof *cmds);
    if (st.jobs == NULL || st.ok == NULL || cmds == NULL) {
        free(st.jobs);
        free(st.ok);
        free(cmds);
        free(names.name);
        return fx_error("out of memory");
    }
    size_t marked = 0;
    for (size_t i = 0; i < names.count; i++) {
        char path[CR_PATH];
        if (cr_join(path, dir, names.name[i])) {
            (void)add_job(&st, cmds, path, crf, &marked);
        }
    }
    (void)printf("%zu to convert, %zu already all-intra\n", st.count, marked);
    size_t pool_failed = 0;
    if (st.count > 0) {
        pool_failed = cr_run_pool(cmds, st.count, (size_t)jobs, on_done, &st);
    }
    cr_progress_end();
    size_t bad = 0;
    for (size_t i = 0; i < st.count; i++) {
        const char *name = cr_basename(st.jobs[i].src);
        if (!st.ok[i]) {
            (void)fprintf(stderr, "FAIL %s: ffmpeg did not finish\n", name);
            (void)unlink(st.jobs[i].tmp);
            bad++;
        } else if (!same_film(st.jobs[i].src, st.jobs[i].tmp, err)) {
            (void)fprintf(stderr, "FAIL %s: %s; the original is untouched\n", name, err);
            (void)unlink(st.jobs[i].tmp);
            bad++;
        } else if (rename(st.jobs[i].tmp, st.jobs[i].src) != 0) {
            (void)fprintf(stderr, "FAIL %s: could not replace the original\n", name);
            (void)unlink(st.jobs[i].tmp);
            bad++;
        } else {
            (void)printf("all-intra: %s\n", name);
        }
    }
    (void)pool_failed;
    for (size_t i = 0; i < st.count; i++) {
        cr_argv_free(&cmds[i]);
    }
    free(cmds);
    free(st.jobs);
    free(st.ok);
    free(names.name);
    if (bad > 0) {
        return fx_error("%zu file(s) failed", bad);
    }
    (void)printf("done %s\n", src);
    return 0;
}

static const struct cr_param params[] = {
    {"target", CR_K_FILE_IN, true, true, NULL, NULL, "a clip, or a folder of clips (mp4, mov, mkv, m4v)"},
    {"crf", CR_K_INT, false, false, "15", NULL, "x264 quality (lower is better)"},
    {"jobs", CR_K_INT, false, false, "2", NULL, "clips converted at the same time"},
};

const struct cr_tool cr_tool_intra = {
    .name = "intra",
    .group = "Footage",
    .summary = "Re-encode clips all-intra, in place, so reverse and random playback are cheap",
    .details = "Every frame becomes a keyframe. A clip is marked with the stream comment 'intra' and skipped\n"
               "next time. The copy is written beside the original and replaces it only when ffmpeg succeeded\n"
               "and the copy has the same frame count (where the container says one) and the same duration\n"
               "within 0.1 s. Sound is copied.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
