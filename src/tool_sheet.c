/* cutroom sheet: contact sheets of a clip, to look at footage without playing it. */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fxutil.h"
#include "media.h"
#include "tools.h"

#define MAX_TIMES 8
#define MAX_SHEET_PIXELS 30000

static int fail_ffmpeg(const char *what, const char *err)
{
    return fx_error("%s: ffmpeg failed (%s)", what, err);
}

/* Runs ffmpeg writing `target`; a sheet in one file is written under a part name and renamed. */
static bool make_one(struct cr_argv *a, const char *target, const char *part, char err[CR_ERR])
{
    bool ok = cr_run(a, NULL, NULL, false, err);
    cr_argv_free(a);
    if (!ok) {
        (void)unlink(part);
        return false;
    }
    if (rename(part, target) != 0) {
        (void)unlink(part);
        return CR_FAIL(err, "cannot write %.300s", target);
    }
    return true;
}

static void label(char out[320], bool text, int fontsize, const char *expr)
{
    if (!text) {
        out[0] = '\0';
        return;
    }
    (void)snprintf(out, 320, ",drawtext=text='%s':x=5:y=5:fontcolor=yellow:fontsize=%d:box=1:boxcolor=black@0.6", expr,
                   fontsize);
}

static int do_grid(const char *in, const char *out, const struct cr_probe *p, double step, long cols, long width,
                   bool text)
{
    char err[CR_ERR] = "";
    char part[CR_PATH];
    char lab[320];
    char vf[1024];
    long n = (long)(p->duration / step) + 1;
    long rows = (n + cols - 1) / cols;
    double tile_h = (double)width * (double)p->height / (double)p->width;
    if ((double)rows * tile_h > MAX_SHEET_PIXELS) {
        return fx_error("%ld frames in %ld columns make a sheet %.0f pixels tall: raise --step or --cols", n, cols,
                        (double)rows * tile_h);
    }
    label(lab, text, 10 + (int)(width / 20), "%{n}");
    (void)snprintf(vf, sizeof vf, "fps=%.9g,scale=%ld:-2%s,tile=%ldx%ld", 1.0 / step, width, lab, cols, rows);
    if (!fx_part_name(out, part)) {
        return fx_error("path too long");
    }
    struct cr_argv a;
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-i", in, "-vf", vf, "-frames:v", "1", "-q:v", "3", part, (char *)NULL);
    if (!make_one(&a, out, part, err)) {
        return fail_ffmpeg(in, err);
    }
    (void)printf("%ld frames, one every %g s, %ld columns x %ld rows\n", n, step, cols, rows);
    (void)printf("done %s\n", out);
    return 0;
}

/* The path of page k (1-based) of a log sheet: <stem>-01.jpg. */
static bool page_path(const char *out, size_t k, char path[CR_PATH])
{
    const char *dot = strrchr(out, '.');
    const char *slash = strrchr(out, '/');
    if (dot == NULL || (slash != NULL && dot < slash)) {
        dot = out + strlen(out);
    }
    int w = snprintf(path, CR_PATH, "%.*s-%02zu%s", (int)(dot - out), out, k, dot);
    return w > 0 && w < CR_PATH;
}

static int do_log(const char *in, const char *out, double step, long cols, long rows, long width, bool text)
{
    char err[CR_ERR] = "";
    char pattern[CR_PATH];
    char path[CR_PATH];
    char lab[320];
    char vf[1024];
    const char *dot = strrchr(out, '.');
    const char *slash = strrchr(out, '/');
    if (dot == NULL || (slash != NULL && dot < slash)) {
        dot = out + strlen(out);
    }
    int w = snprintf(pattern, sizeof pattern, "%.*s-%%02d%s", (int)(dot - out), out, dot);
    if (w <= 0 || (size_t)w >= sizeof pattern) {
        return fx_error("path too long");
    }
    for (size_t k = 1; page_path(out, k, path) && cr_exists(path); k++) {
        (void)unlink(path); /* pages of an earlier run */
    }
    label(lab, text, 10 + (int)(width / 20), "%{pts\\:flt}");
    (void)snprintf(vf, sizeof vf, "fps=%.9g,scale=%ld:-2%s,tile=%ldx%ld", 1.0 / step, width, lab, cols, rows);
    struct cr_argv a;
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-i", in, "-vf", vf, "-q:v", "5", pattern, (char *)NULL);
    bool ok = cr_run(&a, NULL, NULL, false, err);
    cr_argv_free(&a);
    if (!ok) {
        return fail_ffmpeg(in, err);
    }
    size_t pages = 0;
    while (page_path(out, pages + 1, path) && cr_exists(path)) {
        pages++;
    }
    if (pages == 0) {
        return fx_error("%s: no frames came out", in);
    }
    (void)printf("%zu page(s) of %ld x %ld tiles, one tile every %g s\n", pages, cols, rows, step);
    (void)page_path(out, 1, path);
    (void)printf("done %s\n", path);
    return 0;
}

static int do_pair(const char *in, const char *out, const struct cr_probe *p, const char *times_text, long width,
                   bool text)
{
    char err[CR_ERR] = "";
    char part[CR_PATH];
    double times[MAX_TIMES];
    size_t count = 0;
    if (times_text == NULL) {
        times[count++] = p->duration / 4.0 < 1.0 ? p->duration / 4.0 : 1.0;
        times[count++] = p->duration / 2.0;
    } else {
        for (const char *s = times_text; *s != '\0' && count < MAX_TIMES;) {
            char *end = NULL;
            double t = strtod(s, &end);
            if (end == s || (*end != ',' && *end != '\0')) {
                return fx_error("--times wants seconds separated by commas, not '%.40s'", times_text);
            }
            times[count++] = t;
            s = *end == ',' ? end + 1 : end;
        }
    }
    if (count == 0) {
        return fx_error("--times is empty");
    }
    struct cr_argv a;
    char graph[2048];
    size_t at = 0;
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_add(&a, "-y");
    for (size_t i = 0; i < count; i++) {
        if (times[i] < 0.0 || times[i] >= p->duration) {
            cr_argv_free(&a);
            return fx_error("time %g s is outside the clip (%.2f s long)", times[i], p->duration);
        }
        cr_argv_add(&a, "-ss");
        cr_argv_addf(&a, "%.3f", times[i]);
        cr_argv_add(&a, "-i");
        cr_argv_add(&a, in);
        char lab[320];
        char expr[64];
        (void)snprintf(expr, sizeof expr, "%.2f s", times[i]);
        label(lab, text, 10 + (int)(width / 20), expr);
        int w = snprintf(graph + at, sizeof graph - at, "%s[%zu:v]scale=%ld:-2%s[v%zu]", i > 0 ? ";" : "", i, width,
                         lab, i);
        if (w < 0 || (size_t)w >= sizeof graph - at) {
            cr_argv_free(&a);
            return fx_error("too many times");
        }
        at += (size_t)w;
    }
    if (count > 1) {
        int w = snprintf(graph + at, sizeof graph - at, ";");
        at += (size_t)w;
        for (size_t i = 0; i < count; i++) {
            w = snprintf(graph + at, sizeof graph - at, "[v%zu]", i);
            at += (size_t)w;
        }
        (void)snprintf(graph + at, sizeof graph - at, "hstack=inputs=%zu[out]", count);
    } else {
        (void)snprintf(graph + at, sizeof graph - at, ";[v0]null[out]");
    }
    if (!fx_part_name(out, part)) {
        cr_argv_free(&a);
        return fx_error("path too long");
    }
    cr_argv_adds(&a, "-filter_complex", graph, "-map", "[out]", "-frames:v", "1", "-q:v", "3", part, (char *)NULL);
    if (!make_one(&a, out, part, err)) {
        return fail_ffmpeg(in, err);
    }
    (void)printf("%zu frame(s) side by side\n", count);
    (void)printf("done %s\n", out);
    return 0;
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char in[CR_PATH];
    char out[CR_PATH];
    struct cr_probe p;
    const char *mode = cr_arg(args, "mode");
    long cols = cr_arg_int(args, "cols");
    long rows = cr_arg_int(args, "rows");
    long width = cr_arg_int(args, "width");
    double step = cr_arg_num(args, "step");
    cr_expand(cr_arg(args, "file"), in);
    cr_expand(cr_arg(args, "out"), out);
    if (cols < 1 || rows < 1 || width < 16 || step <= 0.0) {
        return fx_error("cols and rows must be at least 1, width at least 16, step above 0");
    }
    if (!cr_probe(in, &p, err)) {
        return fx_error("%s", err);
    }
    if (p.width <= 0 || p.duration <= 0.0) {
        return fx_error("%.300s has no picture to sheet", in);
    }
    bool text = fx_filter_exists("drawtext");
    if (!text) {
        (void)printf("note: this ffmpeg has no drawtext filter, so the tiles carry no labels\n");
    }
    if (strcmp(mode, "log") == 0) {
        return do_log(in, out, step, cols, rows, width, text);
    }
    if (strcmp(mode, "pair") == 0) {
        return do_pair(in, out, &p, cr_arg(args, "times"), width, text);
    }
    return do_grid(in, out, &p, step, cols, width, text);
}

static const struct cr_param params[] = {
    {"file", CR_K_FILE_IN, true, true, NULL, NULL, "the clip"},
    {"out", CR_K_FILE_OUT, false, false, "sheet.jpg", NULL, "the picture (log mode: <stem>-01.jpg, -02.jpg ...)"},
    {"mode", CR_K_CHOICE, false, false, "grid", "grid|log|pair",
     "grid: one picture, a frame every STEP s with its number; log: timestamped tiles in pages; pair: frames at "
     "--times side by side"},
    {"step", CR_K_FLOAT, false, false, "2", NULL, "seconds between two tiles (grid, log)"},
    {"cols", CR_K_INT, false, false, "4", NULL, "tiles per row"},
    {"rows", CR_K_INT, false, false, "5", NULL, "tile rows per page (log)"},
    {"width", CR_K_INT, false, false, "480", NULL, "width of one tile in pixels"},
    {"times", CR_K_TEXT, false, false, NULL, NULL, "pair: seconds, comma separated (default: near the start and the middle)"},
};

const struct cr_tool cr_tool_sheet = {
    .name = "sheet",
    .group = "Footage",
    .summary = "Contact sheets: a numbered grid, timestamped log pages, or frames side by side",
    .details = "To see what a clip holds without playing it. Labels need an ffmpeg with the drawtext filter;\n"
               "without it the sheets are made unlabelled and the tool says so.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
