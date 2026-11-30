/* cutroom proxy: light working copies of footage with a short GOP, for frame-accurate seeking. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fxutil.h"
#include "media.h"
#include "tools.h"

#define VIDEO_EXT "mp4,mov,mts,m2ts,mkv,m4v,avi,webm,mxf,mpg"

struct job {
    char src[CR_PATH];
    char part[CR_PATH];
    char fin[CR_PATH];
    bool tonemap;
};

struct state {
    struct job *jobs;
    size_t count;
    size_t finished;
};

static void on_done(void *ctx, size_t i, bool ok)
{
    struct state *s = ctx;
    s->finished++;
    if (ok && cr_file_size(s->jobs[i].part) > 0 && rename(s->jobs[i].part, s->jobs[i].fin) == 0) {
        (void)printf("\n%s\n", cr_basename(s->jobs[i].fin));
    } else {
        (void)unlink(s->jobs[i].part);
        s->jobs[i].tonemap = false;
        s->jobs[i].fin[0] = '\0'; /* marks the failure */
        (void)fprintf(stderr, "\nFAIL %s\n", cr_basename(s->jobs[i].src));
    }
    cr_progress(s->finished, s->count);
}

static bool is_hdr(const char *path)
{
    char transfer[64];
    return fx_probe_video(path, "stream=color_transfer", transfer) &&
           (strcmp(transfer, "arib-std-b67") == 0 || strcmp(transfer, "smpte2084") == 0);
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char src[CR_PATH];
    char out_dir[CR_PATH];
    cr_expand(cr_arg(args, "src"), src);
    cr_expand(cr_arg(args, "out_dir"), out_dir);
    long height = cr_arg_int(args, "height");
    double fps = cr_arg_num(args, "fps");
    long crf = cr_arg_int(args, "crf");
    long gop = cr_arg_int(args, "gop");
    long jobs = cr_arg_int(args, "jobs");
    const char *mode = cr_arg(args, "tonemap");
    if (height < 16 || fps <= 0.0 || crf < 0 || crf > 51 || gop < 1 || jobs < 1) {
        return fx_error("height must be at least 16, fps above 0, crf 0..51, gop and jobs at least 1");
    }
    struct fx_names names = {NULL, 0};
    char dir[CR_PATH];
    if (fx_is_dir(src)) {
        snprintf(dir, sizeof dir, "%s", src);
        if (!fx_list_dir(src, VIDEO_EXT, &names, err)) {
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
    if (!cr_mkdirs(out_dir)) {
        free(names.name);
        return fx_error("cannot create %.300s", out_dir);
    }
    struct state st = {calloc(names.count > 0 ? names.count : 1, sizeof *st.jobs), 0, 0};
    struct cr_argv *cmds = calloc(names.count > 0 ? names.count : 1, sizeof *cmds);
    if (st.jobs == NULL || cmds == NULL) {
        free(st.jobs);
        free(cmds);
        free(names.name);
        return fx_error("out of memory");
    }
    size_t skipped = 0;
    for (size_t i = 0; i < names.count; i++) {
        struct job *j = &st.jobs[st.count];
        char stem[300];
        char outname[320];
        if (strstr(names.name[i], ".part.") != NULL || !cr_join(j->src, dir, names.name[i])) {
            continue;
        }
        (void)snprintf(stem, sizeof stem, "%s", names.name[i]);
        char *dot = strrchr(stem, '.');
        if (dot != NULL && dot != stem) {
            *dot = '\0';
        }
        (void)snprintf(outname, sizeof outname, "%.290s.mp4", stem);
        if (!cr_join(j->fin, out_dir, outname) || !fx_part_name(j->fin, j->part)) {
            (void)fprintf(stderr, "skipping %.80s: path too long\n", names.name[i]);
            continue;
        }
        if (cr_file_size(j->fin) > 0) {
            skipped++;
            continue;
        }
        j->tonemap = strcmp(mode, "hlg") == 0 || (strcmp(mode, "auto") == 0 && is_hdr(j->src));
        struct cr_argv *a = &cmds[st.count];
        char vf[1024];
        (void)snprintf(vf, sizeof vf, "fps=%g,scale=-2:%ld:flags=bicubic%s,format=yuv420p", fps, height,
                       j->tonemap ? ",zscale=t=linear:npl=100,format=gbrpf32le,zscale=p=bt709,tonemap=hable:desat=0,"
                                    "zscale=t=bt709:m=bt709:r=tv"
                                  : "");
        cr_argv_init(a);
        fx_ffmpeg_argv(a);
        cr_argv_adds(a, "-y", "-i", j->src, "-vf", vf, "-c:v", "libx264", "-preset", "veryfast", (char *)NULL);
        cr_argv_add(a, "-crf");
        cr_argv_addf(a, "%ld", crf);
        cr_argv_add(a, "-g");
        cr_argv_addf(a, "%ld", gop);
        cr_argv_adds(a, "-an", j->part, (char *)NULL);
        st.count++;
    }
    (void)printf("%zu to make, %zu already there (%s)\n", st.count, skipped, out_dir);
    size_t failed = 0;
    if (st.count > 0) {
        size_t total = st.count;
        failed = cr_run_pool(cmds, total, (size_t)jobs, on_done, &st);
    }
    cr_progress_end();
    for (size_t i = 0; i < names.count && i < st.count; i++) {
        cr_argv_free(&cmds[i]);
    }
    free(cmds);
    free(st.jobs);
    free(names.name);
    if (failed > 0) {
        return fx_error("%zu proxy(ies) failed", failed);
    }
    (void)printf("done %s\n", out_dir);
    return 0;
}

static const struct cr_param params[] = {
    {"src", CR_K_FILE_IN, true, true, NULL, NULL, "a clip, or a folder of clips"},
    {"out_dir", CR_K_DIR, true, true, NULL, NULL, "where the proxies go (NAME.mp4 each)"},
    {"height", CR_K_INT, false, false, "960", NULL, "picture height; the width follows the aspect ratio"},
    {"fps", CR_K_FLOAT, false, false, "30", NULL, "frame rate of the proxies"},
    {"crf", CR_K_INT, false, false, "17", NULL, "x264 quality (lower is better)"},
    {"gop", CR_K_INT, false, false, "10", NULL, "frames between keyframes (short = precise seeking)"},
    {"jobs", CR_K_INT, false, false, "2", NULL, "clips made at the same time"},
    {"tonemap", CR_K_CHOICE, false, false, "auto", "auto|hlg|none",
     "hlg: HLG/PQ to SDR bt709; none: only scale; auto: decide per clip from its transfer function"},
};

const struct cr_tool cr_tool_proxy = {
    .name = "proxy",
    .group = "Footage",
    .summary = "Make light working copies of clips with a short GOP (HDR to SDR when needed)",
    .details = "Small H.264 copies without sound, a keyframe every few frames, so seeking is cheap and exact.\n"
               "A copy that already exists is kept; each is written as NAME.part.mp4 and renamed when ffmpeg\n"
               "succeeded.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
