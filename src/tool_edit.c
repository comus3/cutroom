/* cutroom plan / render / extras: the beat-synced fast-cut editor. */
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "beat.h"
#include "clipinfo.h"
#include "dsp.h"
#include "media.h"
#include "plan.h"
#include "proc.h"
#include "project.h"
#include "tools.h"

/* The usable clips of clips.json with their measurements (which scan has cached). */
struct loaded {
    struct cr_clip *clips;
    struct cr_clipinfo *info;
    size_t n;
};

static void loaded_free(struct loaded *l)
{
    for (size_t i = 0; l->info != NULL && i < l->n; i++) {
        cr_clipinfo_free(&l->info[i]);
    }
    free(l->clips);
    free(l->info);
    memset(l, 0, sizeof *l);
}

static bool load_footage(const struct cr_args *args, double trim, double min_usable, struct loaded *out,
                         char err[CR_ERR])
{
    struct cr_clips all;
    struct cr_refs refs;
    const char *cache = cr_arg(args, "cache");
    memset(out, 0, sizeof *out);
    if (!cr_clips_load(cr_arg(args, "clips"), &all, err)) {
        return false;
    }
    if (all.n == 0) {
        cr_clips_free(&all);
        return CR_FAIL(err, "%.300s: no clips (run: cutroom scan)", cr_arg(args, "clips"));
    }
    if (!cr_refs_open(cr_arg(args, "refs"), cache, &refs, err)) {
        cr_clips_free(&all);
        return false;
    }
    out->clips = calloc(all.n, sizeof *out->clips);
    out->info = calloc(all.n, sizeof *out->info);
    bool ok = out->clips != NULL && out->info != NULL;
    for (size_t i = 0; ok && i < all.n; i++) {
        if (all.v[i].duration - 2.0 * trim < min_usable) {
            continue;
        }
        if (!cr_clipinfo_get(all.v[i].path, cache, refs.v, refs.n, &out->info[out->n], err)) {
            ok = false;
            break;
        }
        out->clips[out->n++] = all.v[i];
        cr_progress(i + 1, all.n);
    }
    cr_progress_end();
    cr_refs_close(&refs);
    cr_clips_free(&all);
    if (ok && out->n == 0) {
        ok = CR_FAIL(err, "no clip is long enough after trimming");
    }
    if (!ok) {
        loaded_free(out);
    }
    return ok;
}

/* -- plan ---------------------------------------------------------------------------------- */

static int run_plan(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    static struct cr_song song;
    struct cr_plan_opts o = CR_PLAN_DEFAULTS;
    o.fps = (int)cr_arg_int(args, "fps");
    o.length = cr_arg_num(args, "length");
    o.trim = cr_arg_num(args, "trim");
    o.p_stutter = cr_arg_num(args, "p-stutter");
    o.p_hold = cr_arg_num(args, "p-hold");
    o.p_sync = cr_arg_num(args, "p-sync");
    o.p_flash = cr_arg_num(args, "p-flash");
    o.hook = cr_arg_num(args, "hook");
    if (cr_arg_given(args, "seed")) {
        o.seed = (uint64_t)cr_arg_int(args, "seed");
    } else {
        struct timespec now;
        (void)clock_gettime(CLOCK_REALTIME, &now);
        o.seed = (uint64_t)((now.tv_sec ^ now.tv_nsec) & 0x3fffffff);
    }
    if (!cr_song_load(cr_arg(args, "song"), &song, err)) {
        (void)fprintf(stderr, "error: %s (run: cutroom beat SONG)\n", err);
        return 1;
    }
    struct loaded fo;
    struct cr_plan plan;
    struct cr_plan_stats st;
    bool ok = load_footage(args, o.trim, cr_arg_num(args, "min-usable"), &fo, err) &&
              cr_plan_make(&song, fo.clips, fo.info, fo.n, &o, &plan, &st, err);
    if (ok) {
        ok = cr_plan_save(&plan, cr_arg(args, "out"), err);
        if (ok) {
            (void)printf("seed %llu: %zu shots over %.1f s, shot length min %.2f s median %.2f s max %.2f s\n",
                         (unsigned long long)plan.seed, plan.count, (double)plan.total_frames / plan.fps, st.shortest,
                         st.median, st.longest);
            (void)printf("%zu clips, %zu beat-synced, %.0f%% of the shots synced\n", fo.n, st.synced_clips,
                         100.0 * (double)st.synced_shots / (double)plan.count);
            (void)printf("done %s\n", cr_arg(args, "out"));
        }
        cr_plan_free(&plan);
    }
    if (!ok) {
        (void)fprintf(stderr, "error: %s\n", err);
    }
    loaded_free(&fo);
    cr_song_free(&song);
    return ok ? 0 : 1;
}

#define FOOTAGE_PARAMS                                                                                          \
    {"clips", CR_K_FILE_OUT, false, false, "clips.json", NULL, "the clip list (cutroom scan)"},                 \
    {"refs", CR_K_FILE_OUT, false, false, "refs.json", NULL, "JSON list of songs that may be heard in the footage"}, \
    {"cache", CR_K_DIR, false, false, "build/clipinfo", NULL, "where measurements are kept"}

static const struct cr_param plan_params[] = {
    {"song", CR_K_FILE_OUT, false, false, "song.json", NULL, "the beat grid of the edit's song (cutroom beat)"},
    {"out", CR_K_FILE_OUT, false, false, "plan.json", NULL, "the edit to write"},
    FOOTAGE_PARAMS,
    {"length", CR_K_FLOAT, false, false, "3600", NULL, "video length in seconds (the song loops)"},
    {"seed", CR_K_INT, false, false, NULL, NULL, "the same seed gives the same edit (default: a new one each run)"},
    {"fps", CR_K_INT, false, false, "50", NULL, "output frames per second"},
    {"trim", CR_K_FLOAT, false, false, "2", NULL, "seconds ignored at the start and end of every clip"},
    {"min-usable", CR_K_FLOAT, false, false, "1", NULL, "clips shorter than this after trimming are left out"},
    {"p-sync", CR_K_FLOAT, false, false, "0.7", NULL, "chance a shot uses beat-synced footage when there is some"},
    {"hook", CR_K_FLOAT, false, false, "15", NULL, "the first N seconds use only the strongest shots"},
    {"p-stutter", CR_K_FLOAT, false, false, "0.06", NULL, "chance of a half-beat stutter"},
    {"p-hold", CR_K_FLOAT, false, false, "0.05", NULL, "chance of a long hold on a bar start"},
    {"p-flash", CR_K_FLOAT, false, false, "0.07", NULL, "chance a shot opens with a 2-5 frame flash of another clip"},
};

const struct cr_tool cr_tool_plan = {
    .name = "plan",
    .group = "Edit",
    .summary = "Make a random beat-synced fast-cut edit of the scanned footage over the looping song",
    .details = "Cuts fall on beats (short where the music is loud, stutters, holds, flash cuts). Shots prefer\n"
               "footage in which the song is heard, started on a matching beat and nudged to the song's tempo,\n"
               "so movement stays on the beat. Candidates are scored on motion, sharpness, contrast with the\n"
               "previous shot and reuse.",
    .params = plan_params,
    .param_count = sizeof plan_params / sizeof plan_params[0],
    .mem_cap = "4G",
    .run = run_plan,
};

/* -- render -------------------------------------------------------------------------------- */

static bool has_nvenc(void)
{
    struct cr_argv a;
    char *out = NULL;
    char err[CR_ERR];
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffmpeg", "-hide_banner", "-v", "error", "-encoders", (char *)NULL);
    bool ok = cr_run(&a, &out, NULL, true, err) && strstr(out, "h264_nvenc") != NULL &&
              access("/dev/nvidia0", F_OK) == 0;
    cr_argv_free(&a);
    free(out);
    return ok;
}

static void add_encoder(struct cr_argv *a, bool nvenc, int fps)
{
    if (nvenc) {
        cr_argv_adds(a, "-c:v", "h264_nvenc", "-preset", "p5", "-rc", "vbr", "-cq", "20", "-b:v", "0", "-bf", "0",
                     "-profile:v", "high", (char *)NULL);
    } else {
        cr_argv_adds(a, "-c:v", "libx264", "-preset", "veryfast", "-crf", "20", "-bf", "0", (char *)NULL);
    }
    cr_argv_add(a, "-g");
    cr_argv_addf(a, "%d", fps);
}

struct render_progress {
    size_t done, total, failed;
};

static void shot_done(void *ctx, size_t i, bool ok)
{
    struct render_progress *p = ctx;
    (void)i;
    p->done++;
    p->failed += ok ? 0U : 1U;
    cr_progress(p->done, p->total);
}

static int run_render(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    struct cr_plan plan;
    if (!cr_plan_load(cr_arg(args, "plan"), &plan, err)) {
        (void)fprintf(stderr, "error: %s (run: cutroom plan)\n", err);
        return 1;
    }
    const char *enc = cr_arg(args, "enc");
    bool nvenc = strcmp(enc, "nvenc") == 0 || (strcmp(enc, "auto") == 0 && has_nvenc());
    long scale = cr_arg_int(args, "scale");
    double preview = cr_arg_num(args, "preview");
    long jobs = cr_arg_int(args, "jobs");
    jobs = jobs < 1 ? 1 : jobs > 16 ? 16 : jobs; /* a typo must not start hundreds of encoders */
    const char *seg_dir = cr_arg(args, "segments");
    char out[CR_PATH];
    char out_dir[CR_PATH];
    cr_expand(cr_arg(args, "out"), out);
    cr_dirname(out, out_dir);
    size_t count = plan.count;
    if (preview > 0.0) {
        count = 0;
        while (count < plan.count && (double)plan.shots[count].at < preview * plan.fps) {
            count++;
        }
    }
    char (*names)[CR_PATH] = calloc(count > 0 ? count : 1, sizeof *names);
    struct cr_argv *cmds = calloc(count > 0 ? count : 1, sizeof *cmds);
    char (*parts)[CR_PATH] = calloc(count > 0 ? count : 1, sizeof *parts);
    size_t *which = calloc(count > 0 ? count : 1, sizeof *which);
    bool ok = names != NULL && cmds != NULL && parts != NULL && which != NULL && count > 0 && cr_mkdirs(seg_dir) &&
              cr_mkdirs(out_dir);
    if (!ok) {
        (void)CR_FAIL(err, count == 0 ? "the plan has no shots in that range" : "cannot prepare the render");
    }
    /* every shot is its own small file, named by what it is made of: an unchanged shot of an
     * earlier render is not rendered again */
    size_t todo = 0;
    long total_frames = 0;
    for (size_t i = 0; ok && i < count; i++) {
        const struct cr_shot *s = &plan.shots[i];
        const char *clip = plan.clips[s->clip];
        char what[CR_PATH + 160];
        char file[40];
        (void)snprintf(what, sizeof what, "%s|%lld|%.3f|%ld|%.5f|%ld|%d|%d", clip, (long long)cr_file_size(clip),
                       s->start, s->frames, s->speed, scale, nvenc ? 1 : 0, plan.fps);
        (void)snprintf(file, sizeof file, "%016llx.mp4", (unsigned long long)cr_hash_str(what, CR_HASH_START));
        ok = cr_join(names[i], seg_dir, file);
        total_frames += s->frames;
        if (!ok || cr_exists(names[i])) {
            continue;
        }
        bool again = false; /* the same shot twice in one plan is rendered once */
        for (size_t k = 0; k < todo && !again; k++) {
            again = strcmp(names[which[k]], names[i]) == 0;
        }
        if (again) {
            continue;
        }
        char vf[160];
        int w = 0;
        if (scale > 0) {
            w += snprintf(vf + w, sizeof vf - (size_t)w, "scale=-2:%ld,", scale);
        }
        if (s->speed < 0.99999 || s->speed > 1.00001) {
            w += snprintf(vf + w, sizeof vf - (size_t)w, "setpts=(PTS-STARTPTS)/%.5f,", s->speed);
        }
        (void)snprintf(vf + w, sizeof vf - (size_t)w, "fps=%d,format=yuv420p", plan.fps);
        (void)snprintf(parts[todo], CR_PATH, "%.4000s.part.mp4", names[i]);
        struct cr_argv *a = &cmds[todo];
        cr_argv_init(a);
        cr_argv_adds(a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", "-y", "-ss", (char *)NULL);
        cr_argv_addf(a, "%.3f", s->start);
        cr_argv_adds(a, "-i", clip, "-an", "-vf", vf, "-frames:v", (char *)NULL);
        cr_argv_addf(a, "%ld", s->frames);
        add_encoder(a, nvenc, plan.fps);
        cr_argv_add(a, "-video_track_timescale");
        cr_argv_addf(a, "%d", plan.fps * 1000);
        cr_argv_add(a, parts[todo]);
        which[todo] = i;
        todo++;
    }
    if (ok) {
        (void)printf("%zu shots, %zu to render with %ld jobs (%s)\n", count, todo, jobs, nvenc ? "nvenc" : "x264");
        struct render_progress p = {0, todo, 0};
        (void)cr_run_pool(cmds, todo, (size_t)(jobs > 0 ? jobs : 1), shot_done, &p);
        cr_progress_end();
        for (size_t k = 0; k < todo; k++) {
            /* a shot counts only when ffmpeg finished it and it is not empty */
            if (cr_file_size(parts[k]) > 0 && rename(parts[k], names[which[k]]) == 0) {
                continue;
            }
            (void)unlink(parts[k]);
            if (ok) {
                const struct cr_shot *s = &plan.shots[which[k]];
                ok = CR_FAIL(err, "shot %zu could not be rendered (%.200s at %.2f s)", which[k] + 1,
                             cr_basename(plan.clips[s->clip]), s->start);
            }
        }
    }
    for (size_t k = 0; k < todo; k++) {
        cr_argv_free(&cmds[k]);
    }
    /* join the shots (no re-encode) and lay the looping song under them, faded out at the end */
    char list[CR_PATH] = "";
    if (ok) {
        char build_dir[CR_PATH];
        cr_dirname(seg_dir, build_dir);
        ok = cr_join(list, build_dir, "concat.txt");
        FILE *f = ok ? fopen(list, "w") : NULL;
        ok = f != NULL;
        for (size_t i = 0; ok && i < count; i++) {
            char abs[CR_PATH];
            ok = cr_absolute(names[i], abs) && strchr(abs, '\'') == NULL && fprintf(f, "file '%s'\n", abs) > 0;
        }
        if (f != NULL) {
            ok = fclose(f) == 0 && ok;
        }
        if (!ok) {
            (void)CR_FAIL(err, "cannot write the shot list (a path with a quote in it?)");
        }
    }
    if (ok) {
        double total = (double)total_frames / plan.fps;
        double fade = fmin(3.0, total / 4.0);
        char part[CR_PATH + 16];
        (void)snprintf(part, sizeof part, "%s.part.mp4", out);
        struct cr_argv a;
        cr_argv_init(&a);
        cr_argv_adds(&a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "concat", "-safe", "0",
                     "-i", list, "-stream_loop", "-1", "-i", plan.song, "-map", "0:v", "-map", "1:a", "-c:v", "copy",
                     "-af", (char *)NULL);
        cr_argv_addf(&a, "afade=t=out:st=%.3f:d=%.3f", total - fade, fade);
        cr_argv_adds(&a, "-c:a", "aac", "-b:a", "320k", "-t", (char *)NULL);
        cr_argv_addf(&a, "%.3f", total);
        cr_argv_adds(&a, "-movflags", "+faststart", part, (char *)NULL);
        ok = cr_run(&a, NULL, NULL, false, err) && rename(part, out) == 0;
        cr_argv_free(&a);
        if (ok) {
            (void)printf("%.1f min of video\ndone %s\n", total / 60.0, out);
        } else {
            (void)unlink(part);
            (void)CR_FAIL(err, "joining the shots failed");
        }
    }
    if (!ok) {
        (void)fprintf(stderr, "error: %s\n", err);
    }
    free(names);
    free(cmds);
    free(parts);
    free(which);
    cr_plan_free(&plan);
    return ok ? 0 : 1;
}

static const struct cr_param render_params[] = {
    {"plan", CR_K_FILE_OUT, false, false, "plan.json", NULL, "the edit (cutroom plan)"},
    {"out", CR_K_FILE_OUT, false, false, "out/cutroom.mp4", NULL, "the video to write"},
    {"preview", CR_K_FLOAT, false, false, "0", NULL, "only the first N seconds (0 = all)"},
    {"scale", CR_K_INT, false, false, "0", NULL, "output height in pixels (0 = as shot)"},
    {"enc", CR_K_CHOICE, false, false, "auto", "auto|nvenc|x264", "video encoder (auto = nvenc when the machine has it)"},
    {"jobs", CR_K_INT, false, false, "4", NULL, "shots rendered at the same time"},
    {"segments", CR_K_DIR, false, false, "build/segments", NULL, "where rendered shots are kept (delete to free space)"},
};

const struct cr_tool cr_tool_render = {
    .name = "render",
    .group = "Edit",
    .summary = "Render the edit: every shot once (cached), joined without re-encoding, the song looped under it",
    .details = NULL,
    .params = render_params,
    .param_count = sizeof render_params / sizeof render_params[0],
    .mem_cap = "8G",
    .run = run_render,
};

/* -- extras -------------------------------------------------------------------------------- */

static void stamp(double t, char out[32])
{
    long s = (long)t;
    if (s >= 3600) {
        (void)snprintf(out, 32, "%ld:%02ld:%02ld", s / 3600, s % 3600 / 60, s % 60);
    } else {
        (void)snprintf(out, 32, "%ld:%02ld", s / 60, s % 60);
    }
}

struct still {
    double score;
    size_t clip;
    size_t sample;
};

static int best_first(const void *a, const void *b)
{
    double x = ((const struct still *)a)->score;
    double y = ((const struct still *)b)->score;
    return x > y ? -1 : x < y ? 1 : 0;
}

/* Sharp frames in lively moments (motion around them, not motion blur on them), well exposed,
 * and visually different from each other. */
static size_t pick_stills(const struct loaded *fo, struct still *pick, size_t want)
{
    size_t cap = 0;
    for (size_t c = 0; c < fo->n; c++) {
        cap += fo->info[c].n / 5 + 1;
    }
    struct still *cands = calloc(cap > 0 ? cap : 1, sizeof *cands);
    double *tmp = NULL;
    size_t n = 0;
    for (size_t c = 0; cands != NULL && c < fo->n; c++) {
        const struct cr_clipinfo *d = &fo->info[c];
        if (fo->clips[c].duration <= 5.0 || d->n < 45) {
            continue;
        }
        free(tmp);
        tmp = malloc(d->n * sizeof *tmp);
        if (tmp == NULL) {
            break;
        }
        for (size_t i = 0; i < d->n; i++) {
            tmp[i] = (double)d->sharp[i];
        }
        double sharp_med = cr_median(tmp, d->n) + 1e-9;
        for (size_t i = 0; i < d->n; i++) {
            tmp[i] = (double)d->motion[i];
        }
        double motion_med = cr_median(tmp, d->n);
        double motion_p90 = cr_percentile(tmp, d->n, 90.0) + 1e-9;
        for (size_t i = 20; i + 20 < d->n && n < cap; i += 5) {
            if ((double)d->motion[i] > 2.5 * motion_med) {
                continue;
            }
            double live = 0.0;
            for (size_t k = i - 5; k < i + 5; k++) {
                live += (double)d->motion[k] / 10.0;
            }
            double sc = fmin((double)d->sharp[i] / sharp_med, 2.0) * (0.3 + live / motion_p90);
            sc *= 1.0 - fabs((double)d->bright[i] - 0.45);
            cands[n].score = sc;
            cands[n].clip = c;
            cands[n].sample = i;
            n++;
        }
    }
    free(tmp);
    size_t picked = 0;
    if (cands != NULL) {
        qsort(cands, n, sizeof *cands, best_first);
    }
    for (size_t i = 0; cands != NULL && i < n && picked < want; i++) {
        const float *a = fo->info[cands[i].clip].thumb + cands[i].sample * CR_THUMB;
        bool different = true;
        for (size_t k = 0; k < picked && different; k++) {
            const float *b = fo->info[pick[k].clip].thumb + pick[k].sample * CR_THUMB;
            double diff = 0.0;
            for (size_t t = 0; t < CR_THUMB; t++) {
                diff += fabs((double)a[t] - (double)b[t]) / CR_THUMB;
            }
            different = diff > 0.06;
        }
        if (different) {
            pick[picked++] = cands[i];
        }
    }
    free(cands);
    return picked;
}

static void remove_old_thumbs(const char *dir)
{
    struct dirent **list = NULL;
    int n = scandir(dir, &list, NULL, alphasort);
    for (int i = 0; i < n; i++) {
        size_t len = strlen(list[i]->d_name);
        char path[CR_PATH];
        /* only what this tool wrote: NN-name.jpg */
        if (len > 7 && list[i]->d_name[2] == '-' && strcmp(list[i]->d_name + len - 4, ".jpg") == 0 &&
            list[i]->d_name[0] >= '0' && list[i]->d_name[0] <= '9' && cr_join(path, dir, list[i]->d_name)) {
            (void)unlink(path);
        }
        free(list[i]);
    }
    free(list);
}

static int run_extras(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char path[CR_PATH];
    char thumbs[CR_PATH];
    const char *out_dir = cr_arg(args, "out");
    static struct cr_song song;
    struct cr_plan plan;
    if (!cr_song_load(cr_arg(args, "song"), &song, err) || !cr_plan_load(cr_arg(args, "plan"), &plan, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        cr_song_free(&song);
        return 1;
    }
    /* chapters: one per round of the song */
    bool ok = cr_mkdirs(out_dir) && cr_join(path, out_dir, "chapters.txt") && cr_join(thumbs, out_dir, "thumbs") &&
              cr_mkdirs(thumbs);
    FILE *f = ok ? fopen(path, "w") : NULL;
    double total = (double)plan.total_frames / plan.fps;
    int rounds = 0;
    for (double t = 0.0; f != NULL && t < total - 10.0; t += song.duration) {
        char ts[32];
        stamp(t, ts);
        (void)fprintf(f, "%s Round %d\n", ts, ++rounds);
    }
    ok = f != NULL && fclose(f) == 0;
    cr_plan_free(&plan);
    cr_song_free(&song);
    if (!ok) {
        (void)fprintf(stderr, "error: cannot write under %.300s\n", out_dir);
        return 1;
    }
    (void)printf("chapters: %d -> %s\n", rounds, path);
    /* thumbnail candidates */
    struct loaded fo;
    long want = cr_arg_int(args, "thumbs");
    want = want < 1 ? 1 : want > 48 ? 48 : want;
    struct still pick[48];
    if (!load_footage(args, 0.0, 5.0, &fo, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    size_t n = pick_stills(&fo, pick, (size_t)want);
    remove_old_thumbs(thumbs);
    for (size_t j = 0; ok && j < n; j++) {
        struct cr_argv a;
        char file[CR_PATH];
        char name[160];
        char stem[100];
        double t = (double)pick[j].sample / CR_CLIP_RATE;
        (void)snprintf(stem, sizeof stem, "%.90s", cr_basename(fo.clips[pick[j].clip].path));
        char *dot = strrchr(stem, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
        (void)snprintf(name, sizeof name, "%02zu-%s-%.1fs.jpg", j + 1, stem, t);
        ok = cr_join(file, thumbs, name);
        cr_argv_init(&a);
        cr_argv_adds(&a, "ffmpeg", "-nostdin", "-v", "error", "-y", "-ss", (char *)NULL);
        cr_argv_addf(&a, "%.2f", t);
        cr_argv_adds(&a, "-i", fo.clips[pick[j].clip].path, "-frames:v", "1", "-q:v", "2", file, (char *)NULL);
        ok = ok && cr_run(&a, NULL, NULL, true, err);
        cr_argv_free(&a);
        cr_progress(j + 1, n);
    }
    cr_progress_end();
    loaded_free(&fo);
    if (ok && n > 0) {
        struct cr_argv a;
        char sheet[CR_PATH];
        char pattern[CR_PATH];
        ok = cr_join(sheet, out_dir, "thumbs-sheet.jpg") && cr_join(pattern, thumbs, "[0-9][0-9]-*.jpg");
        cr_argv_init(&a);
        cr_argv_adds(&a, "ffmpeg", "-nostdin", "-v", "error", "-y", "-pattern_type", "glob", "-i", pattern, "-vf",
                     (char *)NULL);
        cr_argv_addf(&a, "scale=480:-1,tile=4x%zu:padding=6:color=black", (n + 3) / 4);
        cr_argv_adds(&a, "-frames:v", "1", sheet, (char *)NULL);
        ok = ok && cr_run(&a, NULL, NULL, true, err);
        cr_argv_free(&a);
        if (ok) {
            (void)printf("thumbnails: %zu -> %s/, sheet %s\n", n, thumbs, sheet);
        }
    }
    if (!ok) {
        (void)fprintf(stderr, "error: %s\n", err[0] != '\0' ? err : "could not write the thumbnails");
        return 1;
    }
    (void)printf("done %s\n", out_dir);
    return 0;
}

static const struct cr_param extras_params[] = {
    {"song", CR_K_FILE_OUT, false, false, "song.json", NULL, "the beat grid of the edit's song"},
    {"plan", CR_K_FILE_OUT, false, false, "plan.json", NULL, "the edit"},
    FOOTAGE_PARAMS,
    {"out", CR_K_DIR, false, false, "out", NULL, "where chapters.txt, thumbs/ and thumbs-sheet.jpg go"},
    {"thumbs", CR_K_INT, false, false, "12", NULL, "how many thumbnail candidates"},
};

const struct cr_tool cr_tool_extras = {
    .name = "extras",
    .group = "Edit",
    .summary = "For publishing: chapters (one per round of the song) and thumbnail candidates from the footage",
    .details = NULL,
    .params = extras_params,
    .param_count = sizeof extras_params / sizeof extras_params[0],
    .mem_cap = "4G",
    .run = run_extras,
};
