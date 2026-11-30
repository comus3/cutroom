/* cutroom scan / clipinfo: finding the footage and measuring it. */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clipinfo.h"
#include "media.h"
#include "proc.h"
#include "project.h"
#include "tools.h"

static void summary(const char *clip, const struct cr_clipinfo *info, char line[512])
{
    double bright = 0.0;
    double motion = 0.0;
    for (size_t i = 0; i < info->n; i++) {
        bright += (double)info->bright[i] / (double)info->n;
        motion += (double)info->motion[i] / (double)info->n;
    }
    if (info->beat_count > 0) {
        (void)snprintf(line, 512, "%.60s: %5.1fs  bright %.2f motion %.3f  synced to %.30s: %zu beats %.1f-%.1fs, share %.0f%%",
                       cr_basename(clip), (double)info->n / CR_CLIP_RATE, bright, motion, cr_basename(info->ref),
                       info->beat_count, info->beats[0].t, info->beats[info->beat_count - 1].t, info->share * 100.0);
    } else {
        (void)snprintf(line, 512, "%.60s: %5.1fs  bright %.2f motion %.3f  no song sync", cr_basename(clip),
                       (double)info->n / CR_CLIP_RATE, bright, motion);
    }
}

static int run_clipinfo(const struct cr_args *args)
{
    struct cr_refs refs;
    struct cr_clipinfo info;
    char err[CR_ERR] = "";
    const char *cache = cr_arg(args, "cache");
    if (!cr_refs_open(cr_arg(args, "refs"), cache, &refs, err) ||
        !cr_clipinfo_get(cr_arg(args, "clip"), cache, refs.v, refs.n, &info, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        cr_refs_close(&refs);
        return 1;
    }
    char line[512];
    summary(cr_arg(args, "clip"), &info, line);
    (void)printf("%s\n", line);
    cr_clipinfo_free(&info);
    cr_refs_close(&refs);
    return 0;
}

static const struct cr_param clipinfo_params[] = {
    {"clip", CR_K_FILE_IN, true, true, NULL, NULL, "the clip to measure"},
    {"refs", CR_K_FILE_OUT, false, false, "refs.json", NULL, "JSON list of songs that may be heard in the footage"},
    {"cache", CR_K_DIR, false, false, "build/clipinfo", NULL, "where measurements are kept"},
};

const struct cr_tool cr_tool_clipinfo = {
    .name = "clipinfo",
    .group = "Footage",
    .summary = "Measure one clip: brightness, motion, sharpness, and which song's beats are heard in it",
    .details = "Results are cached per clip (path + size). With refs.json, the clip's sound is matched against\n"
               "each song; where one is audible the clip gets that song's beat grid in clip time.",
    .params = clipinfo_params,
    .param_count = sizeof clipinfo_params / sizeof clipinfo_params[0],
    .mem_cap = "4G",
    .run = run_clipinfo,
};

/* -- scan ---------------------------------------------------------------------------------- */

struct names {
    char (*v)[CR_PATH];
    size_t n;
    size_t cap;
};

static bool wanted(const char *name, const char *exts)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return false;
    }
    size_t len = strlen(dot + 1);
    for (const char *p = exts; *p != '\0';) {
        const char *comma = strchr(p, ',');
        size_t n = comma != NULL ? (size_t)(comma - p) : strlen(p);
        if (n == len && strncasecmp(p, dot + 1, n) == 0) {
            return true;
        }
        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }
    return false;
}

/* Counts (v == NULL) or collects the clips under a directory. */
static void walk(const char *dir, const char *exts, struct names *out, int depth)
{
    struct dirent **list = NULL;
    int n = depth < 8 ? scandir(dir, &list, NULL, alphasort) : 0;
    for (int i = 0; i < n; i++) {
        char path[CR_PATH];
        struct stat st;
        if (list[i]->d_name[0] != '.' && cr_join(path, dir, list[i]->d_name) && stat(path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                walk(path, exts, out, depth + 1);
            } else if (S_ISREG(st.st_mode) && wanted(list[i]->d_name, exts)) {
                if (out->v != NULL && out->n < out->cap) {
                    memcpy(out->v[out->n], path, CR_PATH);
                }
                out->n++;
            }
        }
        free(list[i]);
    }
    free(list);
}

static void pool_done(void *ctx, size_t i, bool ok)
{
    size_t *done = ctx;
    (void)i;
    (void)ok;
    (*done)++;
    cr_progress(*done, done[1]);
}

static int run_scan(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char dir[CR_PATH];
    const char *clips_path = cr_arg(args, "clips");
    const char *cache = cr_arg(args, "cache");
    const char *refs_path = cr_arg(args, "refs");
    double trim = cr_arg_num(args, "trim");
    double min_usable = cr_arg_num(args, "min-usable");
    cr_expand(cr_arg(args, "dir"), dir);
    struct names found = {NULL, 0, 0};
    walk(dir, cr_arg(args, "ext"), &found, 0);
    found.cap = found.n;
    found.n = 0;
    found.v = calloc(found.cap > 0 ? found.cap : 1, sizeof *found.v);
    struct cr_clips old = {NULL, 0};
    struct cr_clips clips = {NULL, 0};
    if (found.v == NULL || !cr_clips_load(clips_path, &old, err)) {
        (void)fprintf(stderr, "error: %s\n", found.v == NULL ? "out of memory" : err);
        free(found.v);
        return 1;
    }
    walk(dir, cr_arg(args, "ext"), &found, 0);
    size_t count = found.n < found.cap ? found.n : found.cap;
    if (count == 0) {
        (void)fprintf(stderr, "error: no clips (%s) under %.300s\n", cr_arg(args, "ext"), dir);
        free(found.v);
        cr_clips_free(&old);
        return 1;
    }
    for (size_t i = 0; i < count; i++) {
        struct cr_clip clip;
        const struct cr_clip *known = cr_clips_find(&old, found.v[i]);
        memset(&clip, 0, sizeof clip);
        memcpy(clip.path, found.v[i], CR_PATH);
        clip.size = cr_file_size(found.v[i]);
        if (known != NULL && known->size == clip.size) {
            clip.duration = known->duration;
        } else {
            struct cr_probe probe;
            if (!cr_probe(found.v[i], &probe, err)) {
                (void)printf("  skipped %s\n", err);
                continue;
            }
            clip.duration = probe.duration;
        }
        if (!cr_clips_add(&clips, &clip)) {
            break;
        }
    }
    free(found.v);
    cr_clips_free(&old);
    if (!cr_clips_save(clips_path, &clips, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        cr_clips_free(&clips);
        return 1;
    }
    /* measure the usable ones, several at a time, each in its own process */
    struct cr_argv *cmds = calloc(clips.n > 0 ? clips.n : 1, sizeof *cmds);
    size_t usable = 0;
    double footage = 0.0;
    char self[CR_PATH];
    ssize_t self_len = readlink("/proc/self/exe", self, sizeof self - 1);
    if (cmds == NULL || self_len <= 0) {
        (void)fprintf(stderr, "error: cannot start the measuring jobs\n");
        free(cmds);
        cr_clips_free(&clips);
        return 1;
    }
    self[self_len] = '\0';
    for (size_t i = 0; i < clips.n; i++) {
        if (clips.v[i].duration - 2.0 * trim < min_usable) {
            continue;
        }
        footage += clips.v[i].duration - 2.0 * trim;
        cr_argv_init(&cmds[usable]);
        cr_argv_adds(&cmds[usable], self, "clipinfo", clips.v[i].path, "--cache", cache, (char *)NULL);
        if (refs_path != NULL) {
            cr_argv_adds(&cmds[usable], "--refs", refs_path, (char *)NULL);
        }
        usable++;
    }
    (void)printf("%zu clips, %zu usable after %.1f s trim: measuring (cached ones are instant)\n", clips.n, usable,
                 trim);
    /* the reference songs are analysed once here, so the jobs find them in the cache */
    struct cr_refs refs;
    if (!cr_refs_open(refs_path, cache, &refs, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        usable = 0;
        clips.n = 0;
    }
    (void)setenv("CUTROOM_CAPPED", "1", 1); /* the jobs share this tool's ceiling */
    size_t progress[2] = {0, usable};
    long jobs = cr_arg_int(args, "jobs");
    jobs = jobs < 1 ? 1 : jobs > 16 ? 16 : jobs;
    size_t failed = cr_run_pool(cmds, usable, (size_t)jobs, pool_done, progress);
    cr_progress_end();
    for (size_t i = 0; i < usable; i++) {
        cr_argv_free(&cmds[i]);
    }
    free(cmds);
    size_t synced = 0;
    for (size_t i = 0; i < clips.n; i++) {
        struct cr_clipinfo info;
        char line[512];
        if (clips.v[i].duration - 2.0 * trim < min_usable) {
            continue;
        }
        if (cr_clipinfo_get(clips.v[i].path, cache, refs.v, refs.n, &info, err)) {
            summary(clips.v[i].path, &info, line);
            (void)printf("  %s\n", line);
            synced += info.beat_count > 0 ? 1U : 0U;
            cr_clipinfo_free(&info);
        } else {
            (void)printf("  %s\n", err);
        }
    }
    cr_refs_close(&refs);
    (void)printf("%zu clips, %zu usable, %.0f s of usable footage, %zu beat-synced%s\n", clips.n, usable, footage,
                 synced, failed > 0 ? " (some could not be measured)" : "");
    (void)printf("done %s\n", clips_path);
    cr_clips_free(&clips);
    return failed > 0 ? 1 : 0;
}

static const struct cr_param scan_params[] = {
    {"dir", CR_K_DIR, true, false, "~/Videos/rushes", NULL, "where the footage is (searched recursively)"},
    {"clips", CR_K_FILE_OUT, false, false, "clips.json", NULL, "the clip list to write"},
    {"refs", CR_K_FILE_OUT, false, false, "refs.json", NULL, "JSON list of songs that may be heard in the footage"},
    {"cache", CR_K_DIR, false, false, "build/clipinfo", NULL, "where measurements are kept"},
    {"ext", CR_K_TEXT, false, false, "mts,mp4,mov,m2ts,mkv", NULL, "file extensions that are clips"},
    {"trim", CR_K_FLOAT, false, false, "2", NULL, "seconds ignored at the start and end of every clip"},
    {"min-usable", CR_K_FLOAT, false, false, "1", NULL, "clips shorter than this after trimming are left out"},
    {"jobs", CR_K_INT, false, false, "3", NULL, "clips measured at the same time"},
};

const struct cr_tool cr_tool_scan = {
    .name = "scan",
    .group = "Footage",
    .summary = "Find every clip under a directory, write clips.json and measure each clip (cached)",
    .details = NULL,
    .params = scan_params,
    .param_count = sizeof scan_params / sizeof scan_params[0],
    .mem_cap = "8G",
    .run = run_scan,
};
