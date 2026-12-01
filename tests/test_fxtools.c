/* test_fxtools: the footage, effect and output tools on tiny media made here with ffmpeg. */
#include <fcntl.h>
#include <ftw.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "fxutil.h"
#include "media.h"
#include "proc.h"
#include "tools.h"

extern const struct cr_tool cr_tool_ingest;
extern const struct cr_tool cr_tool_proxy;
extern const struct cr_tool cr_tool_intra;
extern const struct cr_tool cr_tool_sheet;
extern const struct cr_tool cr_tool_mosh;
extern const struct cr_tool cr_tool_rot;
extern const struct cr_tool cr_tool_chunks;
extern const struct cr_tool cr_tool_master;

static char root[CR_PATH];

static const char *p(const char *name)
{
    static char buf[8][CR_PATH];
    static int k;
    k = (k + 1) % 8;
    (void)cr_join(buf[k], root, name);
    return buf[k];
}

__attribute__((format(printf, 2, 3))) static int tool(const struct cr_tool *t, const char *fmt, ...)
{
    char line[4096];
    char err[CR_ERR] = "";
    struct cr_argv a;
    struct cr_args args;
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    cr_argv_init(&a);
    if (!fx_split_cmd(line, &a, err) || !cr_args_parse(t, (int)a.n, a.v, &args, err)) {
        (void)fprintf(stderr, "test: bad arguments '%s': %s\n", line, err);
        cr_argv_free(&a);
        return 99;
    }
    int status = t->run(&args);
    cr_argv_free(&a);
    return status;
}

static bool ffmpeg(const char *line)
{
    struct cr_argv a;
    char err[CR_ERR] = "";
    cr_argv_init(&a);
    cr_argv_adds(&a, "nice", "ffmpeg", "-nostdin", "-v", "error", "-y", (char *)NULL);
    bool ok = fx_split_cmd(line, &a, err);
    if (ok) {
        ok = cr_run(&a, NULL, NULL, false, err);
    }
    cr_argv_free(&a);
    return ok;
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static double mean_diff(const unsigned char *a, const unsigned char *b, size_t n)
{
    double sum = 0.0;
    for (size_t i = 0; i < n; i++) {
        sum += fabs((double)a[i] - (double)b[i]);
    }
    return sum / (double)n;
}

/* the mean difference of frame k of two films, 160x120 grey */
struct pair {
    unsigned char *a;
    unsigned char *b;
    size_t na;
    size_t nb;
};

static bool load_pair(const char *fa, const char *fb, struct pair *pr)
{
    char err[CR_ERR] = "";
    pr->a = cr_decode_frames(fa, 30.0, 160, 120, 1, &pr->na, err);
    pr->b = cr_decode_frames(fb, 30.0, 160, 120, 1, &pr->nb, err);
    return pr->a != NULL && pr->b != NULL;
}

static double diff_at(const struct pair *pr, size_t k)
{
    return mean_diff(pr->a + k * 160 * 120, pr->b + k * 160 * 120, 160 * 120);
}

static int g_copies;
static void count_hook(const char *part)
{
    (void)part;
    g_copies++;
}
static void corrupt_hook(const char *part)
{
    g_copies++;
    int fd = open(part, O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        unsigned char x = 0x5A;
        (void)!pwrite(fd, &x, 1, 100);
        (void)close(fd);
    }
}

static bool same_file(const char *a, const char *b)
{
    char err[CR_ERR];
    size_t la = 0;
    size_t lb = 0;
    char *da = cr_read_file(a, &la, err);
    char *db = cr_read_file(b, &lb, err);
    bool same = da != NULL && db != NULL && la == lb && memcmp(da, db, la) == 0;
    free(da);
    free(db);
    return same;
}

static bool put(const char *path, const char *text)
{
    char err[CR_ERR] = "";
    return cr_write_file(path, text, strlen(text), err);
}

static void test_ingest(void)
{
    CHECK(cr_mkdirs(p("card")));
    CHECK(cr_mkdirs(p("rushes")));
    CHECK(put(p("card/C0001.MTS"), "first clip, not really video"));
    CHECK(put(p("card/c0002.mp4"), "second clip"));
    CHECK(put(p("card/notes.txt"), "not a clip"));
    struct stat before;
    CHECK(stat(p("card/C0001.MTS"), &before) == 0);
    struct tm tm;
    CHECK(localtime_r(&before.st_mtime, &tm) != NULL);
    char day[32];
    (void)snprintf(day, sizeof day, "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);

    fx_ingest_hook = count_hook;
    g_copies = 0;
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since 2000-01-01", p("card"), p("rushes")) == 0);
    CHECK(g_copies == 2);
    char target[CR_PATH];
    (void)snprintf(target, sizeof target, "%s/%s/C0001.MTS", p("rushes"), day);
    CHECK(cr_file_size(target) == 28);
    (void)snprintf(target, sizeof target, "%s/%s/c0002.mp4", p("rushes"), day);
    CHECK(cr_file_size(target) == 11);
    (void)snprintf(target, sizeof target, "%s/%s/notes.txt", p("rushes"), day);
    CHECK(!cr_exists(target));
    /* a second run copies nothing */
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since 2000-01-01", p("card"), p("rushes")) == 0);
    CHECK(g_copies == 2);
    /* a clip filmed before --since is left on the card */
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since 2999-01-01 --ext mp4", p("card"), p("rushes")) == 0);
    CHECK(g_copies == 2);
    /* a corrupted copy is caught, deleted, and stops the run; the card is untouched */
    CHECK(put(p("card/c0003.mov"), "a third clip with enough bytes in it to corrupt one of them, byte 100 is here: "
                                             "0123456789012345678901234567890123456789"));
    fx_ingest_hook = corrupt_hook;
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since 2000-01-01", p("card"), p("rushes")) == 1);
    (void)snprintf(target, sizeof target, "%s/%s/c0003.mov", p("rushes"), day);
    CHECK(!cr_exists(target));
    (void)snprintf(target, sizeof target, "%s/%s/c0003.mov.part", p("rushes"), day);
    CHECK(!cr_exists(target));
    struct stat after;
    CHECK(stat(p("card/C0001.MTS"), &after) == 0 && after.st_size == before.st_size &&
          after.st_mtime == before.st_mtime);
    CHECK(cr_file_size(p("card/c0003.mov")) > 100);
    fx_ingest_hook = NULL;
    /* and without the fault it goes through */
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since 2000-01-01", p("card"), p("rushes")) == 0);
    (void)snprintf(target, sizeof target, "%s/%s/c0003.mov", p("rushes"), day);
    CHECK(cr_file_size(target) > 100);
    CHECK(tool(&cr_tool_ingest, "%s --to %s --since nonsense", p("card"), p("rushes")) == 1);
    CHECK(tool(&cr_tool_ingest, "%s --to %s", p("nothere"), p("rushes")) == 1);
}

static bool make_media(void)
{
    char line[1024];
    (void)snprintf(line, sizeof line,
                   "-f lavfi -i testsrc2=size=160x120:rate=30 -f lavfi -i sine=frequency=440 -t 3 -c:v libx264 "
                   "-g 30 -pix_fmt yuv420p -c:a aac -shortest %s",
                   p("a.mp4"));
    bool ok = ffmpeg(line);
    (void)snprintf(line, sizeof line,
                   "-f lavfi -i mandelbrot=size=160x120:rate=30 -f lavfi -i sine=frequency=880 -t 3 -c:v libx264 "
                   "-g 30 -pix_fmt yuv420p -c:a aac -shortest %s",
                   p("b.mp4"));
    return ok && ffmpeg(line);
}

static void test_proxy(void)
{
    struct cr_probe pr;
    char err[CR_ERR] = "";
    CHECK(cr_mkdirs(p("raw")));
    CHECK(put(p("raw/notes.txt"), "x"));
    char cmd[512];
    (void)snprintf(cmd, sizeof cmd, "-i %s -c copy %s", p("a.mp4"), p("raw/one.mp4"));
    CHECK(ffmpeg(cmd));
    (void)snprintf(cmd, sizeof cmd, "-i %s -c copy %s", p("b.mp4"), p("raw/two.mov"));
    CHECK(ffmpeg(cmd));
    CHECK(tool(&cr_tool_proxy, "%s %s --height 60 --fps 15 --crf 28 --gop 5 --jobs 2", p("raw"), p("px")) == 0);
    CHECK(cr_probe(p("px/one.mp4"), &pr, err));
    CHECK(pr.height == 60 && pr.width == 80 && fabs(pr.fps - 15.0) < 0.01 && fabs(pr.duration - 3.0) < 0.2);
    CHECK(!pr.has_audio);
    CHECK(cr_probe(p("px/two.mp4"), &pr, err) && pr.height == 60);
    CHECK(!cr_exists(p("px/one.part.mp4")) && !cr_exists(p("px/notes.mp4")));
    /* a second run keeps what exists */
    struct stat s1;
    struct stat s2;
    CHECK(stat(p("px/one.mp4"), &s1) == 0);
    CHECK(tool(&cr_tool_proxy, "%s %s --height 60 --fps 15 --crf 28 --gop 5", p("raw"), p("px")) == 0);
    CHECK(stat(p("px/one.mp4"), &s2) == 0 && s1.st_mtim.tv_sec == s2.st_mtim.tv_sec &&
          s1.st_mtim.tv_nsec == s2.st_mtim.tv_nsec && s1.st_ino == s2.st_ino);
    /* an HDR (HLG) clip: auto decides from its transfer function and runs the tonemap chain */
    if (fx_filter_exists("zscale") && fx_filter_exists("tonemap")) {
        CHECK(cr_mkdirs(p("hdr")));
        (void)snprintf(cmd, sizeof cmd,
                       "-i %s -t 1 -vf setparams=color_primaries=bt2020:color_trc=arib-std-b67:colorspace=bt2020nc "
                       "-c:v libx264 -pix_fmt yuv420p -an %s",
                       p("a.mp4"), p("hdr/h.mp4"));
        CHECK(ffmpeg(cmd));
        char tr[64];
        CHECK(fx_probe_video(p("hdr/h.mp4"), "stream=color_transfer", tr) && strcmp(tr, "arib-std-b67") == 0);
        CHECK(tool(&cr_tool_proxy, "%s %s --height 48 --crf 30", p("hdr"), p("px_hlg")) == 0);
        CHECK(cr_probe(p("px_hlg/h.mp4"), &pr, err) && pr.height == 48 && pr.width == 64);
        CHECK(fx_probe_video(p("px_hlg/h.mp4"), "stream=color_transfer", tr) && strcmp(tr, "arib-std-b67") != 0);
        /* none: only scales, so the HLG tags stay */
        CHECK(tool(&cr_tool_proxy, "%s %s --height 48 --crf 30 --tonemap none", p("hdr"), p("px_none")) == 0);
        CHECK(cr_probe(p("px_none/h.mp4"), &pr, err) && pr.height == 48);
    }
    CHECK(tool(&cr_tool_proxy, "%s %s --height 4", p("raw"), p("px2")) == 1);
    CHECK(tool(&cr_tool_proxy, "%s %s --tonemap sepia", p("raw"), p("px2")) == 99);
}

static size_t count_non_key_packets(const char *path)
{
    struct cr_argv a;
    char *out = NULL;
    char err[CR_ERR];
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", "packet=flags", "-of",
                 "csv=p=0", path, (char *)NULL);
    size_t bad = 1000000;
    if (cr_run(&a, &out, NULL, true, err)) {
        bad = 0;
        for (const char *line = out; *line != '\0';) {
            bad += strchr(line, 'K') == NULL || strchr(line, 'K') > line + strcspn(line, "\n") ? 1U : 0U;
            line += strcspn(line, "\n");
            line += *line == '\n' ? 1 : 0;
        }
    }
    free(out);
    cr_argv_free(&a);
    return bad;
}

static void test_intra(void)
{
    struct cr_probe before;
    struct cr_probe after;
    char err[CR_ERR] = "";
    char cmd[512];
    CHECK(cr_mkdirs(p("in")));
    (void)snprintf(cmd, sizeof cmd, "-i %s -c copy %s", p("a.mp4"), p("in/a.mp4"));
    CHECK(ffmpeg(cmd));
    CHECK(cr_probe(p("in/a.mp4"), &before, err));
    CHECK(count_non_key_packets(p("in/a.mp4")) > 50);
    CHECK(tool(&cr_tool_intra, "%s --crf 28 --jobs 2", p("in")) == 0);
    CHECK(cr_probe(p("in/a.mp4"), &after, err));
    CHECK(after.frames == before.frames && before.frames == 90);
    CHECK(fabs(after.duration - before.duration) < 0.1 && after.has_audio);
    CHECK(count_non_key_packets(p("in/a.mp4")) == 0);
    char mark[64];
    CHECK(fx_probe_video(p("in/a.mp4"), "stream_tags=handler_name", mark) && strcmp(mark, "intra") == 0);
    CHECK(!cr_exists(p("in/a.intra.mp4")));
    /* a marked clip is skipped: the file is not rewritten */
    struct stat s1;
    struct stat s2;
    CHECK(stat(p("in/a.mp4"), &s1) == 0);
    CHECK(tool(&cr_tool_intra, "%s --crf 28", p("in/a.mp4")) == 0);
    CHECK(stat(p("in/a.mp4"), &s2) == 0 && s1.st_ino == s2.st_ino && s1.st_mtim.tv_nsec == s2.st_mtim.tv_nsec);
    /* a file that is not video fails and is left alone */
    CHECK(put(p("in/broken.mp4"), "this is not a video"));
    CHECK(tool(&cr_tool_intra, "%s", p("in/broken.mp4")) == 1);
    CHECK(cr_file_size(p("in/broken.mp4")) == 19 && !cr_exists(p("in/broken.intra.mp4")));
}

static void test_sheet(void)
{
    struct cr_probe pr;
    char err[CR_ERR] = "";
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode grid --step 0.5 --cols 3 --width 80", p("a.mp4"), p("grid.jpg")) == 0);
    CHECK(cr_probe(p("grid.jpg"), &pr, err) && pr.width == 240 && pr.height >= 60 * 3);
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode log --step 0.25 --cols 4 --rows 2 --width 80", p("a.mp4"),
               p("log.jpg")) == 0);
    CHECK(cr_exists(p("log-01.jpg")) && cr_exists(p("log-02.jpg")) && !cr_exists(p("log-03.jpg")));
    CHECK(cr_probe(p("log-01.jpg"), &pr, err) && pr.width == 320 && pr.height == 120);
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode log --step 1 --cols 4 --rows 2 --width 80", p("a.mp4"),
               p("log.jpg")) == 0);
    CHECK(cr_exists(p("log-01.jpg")) && !cr_exists(p("log-02.jpg"))); /* pages of the earlier run are gone */
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode pair --width 80", p("a.mp4"), p("pair.jpg")) == 0);
    CHECK(cr_probe(p("pair.jpg"), &pr, err) && pr.width == 160 && pr.height == 60);
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode pair --width 80 --times 0.5,1.5,2.5", p("a.mp4"), p("pair3.jpg")) == 0);
    CHECK(cr_probe(p("pair3.jpg"), &pr, err) && pr.width == 240);
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode pair --times 99", p("a.mp4"), p("bad.jpg")) == 1);
    CHECK(!cr_exists(p("bad.jpg")));
    CHECK(tool(&cr_tool_sheet, "%s --out %s --mode grid --step 0.001 --width 480", p("a.mp4"), p("huge.jpg")) == 1);
}

static void test_mosh(void)
{
    struct pair pr;
    struct cr_probe in;
    struct cr_probe out;
    char err[CR_ERR] = "";
    CHECK(put(p("ev.json"),
                        "[{\"t\": 1.5, \"dur\": 1.0, \"pre\": 0.4, \"bloom\": [[0.3, 5]], \"q\": 4, \"fade\": 3}]"));
    /* two shots with other content joined, so the cut is a real cut */
    char line[1024];
    (void)snprintf(line, sizeof line,
                   "-f lavfi -i testsrc2=size=160x120:rate=30 -f lavfi -i mandelbrot=size=160x120:rate=30 -f lavfi "
                   "-i sine=frequency=440 -filter_complex "
                   "[0:v]trim=duration=1.5,setpts=PTS-STARTPTS[a];[1:v]trim=duration=1.5,setpts=PTS-STARTPTS[b];"
                   "[a][b]concat=n=2:v=1:a=0[v] -map [v] -map 2:a -t 3 -c:v libx264 -g 30 -pix_fmt yuv420p -c:a aac "
                   "%s",
                   p("cut.mp4"));
    CHECK(ffmpeg(line));
    CHECK(tool(&cr_tool_mosh, "%s %s --events %s --crf 17", p("cut.mp4"), p("moshed.mp4"), p("ev.json")) == 0);
    CHECK(cr_probe(p("cut.mp4"), &in, err) && cr_probe(p("moshed.mp4"), &out, err));
    CHECK(out.width == 160 && out.height == 120 && in.frames == out.frames && out.has_audio);
    CHECK(fabs(out.duration - in.duration) < 0.1);
    if (load_pair(p("cut.mp4"), p("moshed.mp4"), &pr) && pr.na == pr.nb && pr.na >= 88) {
        /* the cut is at frame 45, the window is frames 33..74 (0.4 s lead-in, 1 s of the new shot) */
        double outside = 0.0;
        double inside = 0.0;
        for (size_t k = 0; k < 30; k++) {
            outside = fmax(outside, diff_at(&pr, k));
        }
        for (size_t k = 80; k < 88; k++) {
            outside = fmax(outside, diff_at(&pr, k));
        }
        for (size_t k = 45; k < 75; k++) {
            inside = fmax(inside, diff_at(&pr, k));
        }
        (void)printf("mosh: worst difference outside the window %.2f, inside %.2f\n", outside, inside);
        CHECK(outside < 6.0);
        CHECK(inside > 12.0);
        CHECK(inside > 3.0 * outside);
    } else {
        CHECK(false);
    }
    free(pr.a);
    free(pr.b);
    /* one cut from options, with the same result as the same cut from a file */
    CHECK(tool(&cr_tool_mosh, "%s %s --at 1.5 --dur 1 --pre 0.4 --bloom 0.3:5 --fade 3", p("cut.mp4"),
               p("moshed2.mp4")) == 0);
    struct pair p2;
    if (load_pair(p("moshed.mp4"), p("moshed2.mp4"), &p2) && p2.na == p2.nb) {
        double worst = 0.0;
        for (size_t k = 0; k < p2.na; k++) {
            worst = fmax(worst, diff_at(&p2, k));
        }
        CHECK(worst < 0.5);
    } else {
        CHECK(false);
    }
    free(p2.a);
    free(p2.b);
    /* refusals */
    CHECK(tool(&cr_tool_mosh, "%s %s --at 1 --dur 25", p("cut.mp4"), p("no.mp4")) == 1);
    CHECK(tool(&cr_tool_mosh, "%s %s --at 1 --dur 1 --pre 0", p("cut.mp4"), p("no.mp4")) == 1);
    CHECK(tool(&cr_tool_mosh, "%s %s", p("cut.mp4"), p("no.mp4")) == 1);
    CHECK(!cr_exists(p("no.mp4")));
    CHECK(put(p("ev2.json"), "[{\"t\":1.0,\"dur\":0.5},{\"t\":1.2,\"dur\":0.5}]"));
    CHECK(tool(&cr_tool_mosh, "%s %s --events %s", p("cut.mp4"), p("no.mp4"), p("ev2.json")) == 1);
    /* two videos: the first whole, then the second moshed onto its last picture */
    struct cr_probe two;
    CHECK(tool(&cr_tool_mosh, "%s %s --then %s", p("a.mp4"), p("two.mp4"), p("b.mp4")) == 0);
    CHECK(cr_probe(p("two.mp4"), &two, err) && two.width == 160 && two.has_audio);
    CHECK(fabs(two.duration - 6.0) < 0.25);
    CHECK(!cr_exists(p("two.mp4.join.mkv")));
    struct pair p3 = {0};
    if (load_pair(p("a.mp4"), p("two.mp4"), &p3) && p3.na >= 80 && p3.nb >= 170) {
        /* the first video is itself before the cut; after it the picture is neither video's own */
        double before = 0.0;
        size_t fb3 = 160U * 120U;
        for (size_t x = 0; x < fb3; x++) {
            double d = fabs((double)p3.a[40 * fb3 + x] - (double)p3.b[40 * fb3 + x]);
            before = d > before ? d : before;
        }
        CHECK(before < 60.0);
    } else {
        CHECK(false);
    }
    free(p3.a);
    free(p3.b);
    CHECK(tool(&cr_tool_mosh, "%s %s --then %s --at 1", p("a.mp4"), p("no.mp4"), p("b.mp4")) == 1);
    CHECK(tool(&cr_tool_mosh, "%s %s --then %s", p("a.mp4"), p("no.mp4"), p("nothere.mp4")) != 0);
    CHECK(!cr_exists(p("no.mp4")));
}

static void test_rot(void)
{
    struct pair pr;
    struct cr_probe in;
    struct cr_probe out;
    char err[CR_ERR] = "";
    const char *common = "--from 1 --level 0:0.8,2:1 --starve-from 0.5 --crf 20";
    CHECK(tool(&cr_tool_rot, "%s %s %s --seed 17", p("a.mp4"), p("rot1.mp4"), common) == 0);
    CHECK(tool(&cr_tool_rot, "%s %s %s --seed 17", p("a.mp4"), p("rot2.mp4"), common) == 0);
    CHECK(tool(&cr_tool_rot, "%s %s %s --seed 99", p("a.mp4"), p("rot3.mp4"), common) == 0);
    CHECK(cr_probe(p("a.mp4"), &in, err) && cr_probe(p("rot1.mp4"), &out, err));
    CHECK(out.width == 160 && out.height == 120 && out.frames == in.frames && out.has_audio);
    CHECK(same_file(p("rot1.mp4"), p("rot2.mp4"))); /* the same seed gives the same film */
    CHECK(!same_file(p("rot1.mp4"), p("rot3.mp4")));
    if (load_pair(p("a.mp4"), p("rot1.mp4"), &pr) && pr.na == pr.nb && pr.na >= 88) {
        double before = 0.0;
        double after = 0.0;
        for (size_t k = 0; k < 30; k++) {
            before = fmax(before, diff_at(&pr, k));
        }
        for (size_t k = 30; k < 88; k++) {
            after = fmax(after, diff_at(&pr, k));
        }
        (void)printf("rot: worst difference before --from %.2f, after %.2f\n", before, after);
        CHECK(before < 6.0);
        CHECK(after > 8.0);
    } else {
        CHECK(false);
    }
    free(pr.a);
    free(pr.b);
    CHECK(tool(&cr_tool_rot, "%s %s --level nonsense", p("a.mp4"), p("no.mp4")) == 1);
    CHECK(tool(&cr_tool_rot, "%s %s --from 10", p("a.mp4"), p("no.mp4")) == 1);
    CHECK(!cr_exists(p("no.mp4")));
}

static void test_chunks(void)
{
    struct cr_probe pr;
    char err[CR_ERR] = "";
    char cmd[1024];
    CHECK(put(p("jobs.json"),
                        "[{\"from\":0,\"to\":1,\"key\":\"k-one\"},{\"from\":1,\"to\":2,\"key\":\"k-two\"},"
                        "{\"from\":2,\"to\":3,\"key\":\"k-three\"}]"));
    (void)snprintf(cmd, sizeof cmd,
                   "--cmd 'ffmpeg -nostdin -v error -y -f lavfi -i testsrc2=size=160x120:rate=30 -ss {from} -t 1 "
                   "-pix_fmt yuv420p -c:v libx264 -g 10 {out}' --jobs 2 --cache %s", p("cache"));
    CHECK(tool(&cr_tool_chunks, "%s %s %s --audio %s", p("jobs.json"), p("joined.mp4"), cmd, p("a.mp4")) == 0);
    CHECK(cr_probe(p("joined.mp4"), &pr, err));
    CHECK(pr.width == 160 && pr.frames == 90 && pr.has_audio && fabs(pr.duration - 3.0) < 0.15);
    CHECK(cr_file_size(p("cache/k-one.mp4")) > 0 && cr_file_size(p("cache/k-three.mp4")) > 0);
    CHECK(!cr_exists(p("cache/k-one.part.mp4")));
    /* the second run reuses every chunk: their files are not touched, and the renderer is not even valid */
    struct stat s1;
    struct stat s2;
    CHECK(stat(p("cache/k-two.mp4"), &s1) == 0);
    CHECK(tool(&cr_tool_chunks, "%s %s --cmd 'false-renderer {out}' --cache %s", p("jobs.json"), p("joined2.mp4"),
               p("cache")) == 0);
    CHECK(stat(p("cache/k-two.mp4"), &s2) == 0 && s1.st_ino == s2.st_ino && s1.st_mtim.tv_nsec == s2.st_mtim.tv_nsec);
    CHECK(cr_probe(p("joined2.mp4"), &pr, err) && pr.frames == 90 && !pr.has_audio);
    /* one chunk changes its key: only it is rendered again; a failing renderer is reported and OUT is not written */
    CHECK(put(p("jobs2.json"),
                        "[{\"from\":0,\"to\":1,\"key\":\"k-one\"},{\"from\":1,\"to\":2,\"key\":\"k-new\"}]"));
    CHECK(tool(&cr_tool_chunks, "%s %s --cmd 'ffmpeg -nostdin -v error -bogus {out}' --cache %s", p("jobs2.json"),
               p("failed.mp4"), p("cache")) == 1);
    CHECK(!cr_exists(p("failed.mp4")) && !cr_exists(p("cache/k-new.mp4")) && !cr_exists(p("cache/k-new.part.mp4")));
    CHECK(cr_exists(p("cache/k-one.mp4")));
    CHECK(tool(&cr_tool_chunks, "%s %s --cmd 'a \"b' --cache %s", p("jobs.json"), p("x.mp4"), p("cache")) == 1);
    CHECK(put(p("badkey.json"), "[{\"from\":0,\"to\":1,\"key\":\"../x\"}]"));
    CHECK(tool(&cr_tool_chunks, "%s %s --cmd 'ffmpeg {out}'", p("badkey.json"), p("x.mp4")) == 1);
}

static void test_master(void)
{
    struct cr_probe pr;
    char err[CR_ERR] = "";
    CHECK(tool(&cr_tool_master, "%s %s --height 60 --audio %s --crf 30 --preset veryfast", p("a.mp4"),
               p("master.mp4"), p("b.mp4")) == 0);
    CHECK(cr_probe(p("master.mp4"), &pr, err));
    CHECK(pr.height == 60 && pr.width == 80 && pr.has_audio && fabs(pr.duration - 3.0) < 0.2 && pr.frames == 90);
    char prof[64];
    CHECK(fx_probe_video(p("master.mp4"), "stream=profile", prof) && strcmp(prof, "High") == 0);
    CHECK(tool(&cr_tool_master, "%s %s --height 2", p("a.mp4"), p("no.mp4")) == 1);
    CHECK(!cr_exists(p("no.mp4")));
}

int main(void)
{
    char dir[] = "/tmp/cutroom-fxtest.XXXXXX";
    if (mkdtemp(dir) == NULL) {
        (void)fprintf(stderr, "cannot make a scratch directory\n");
        return 1;
    }
    (void)snprintf(root, sizeof root, "%s", dir);
    (void)setenv("TMPDIR", root, 1);
    test_ingest();
    if (make_media()) {
        test_proxy();
        test_intra();
        test_sheet();
        test_mosh();
        test_rot();
        test_chunks();
        test_master();
    } else {
        CHECK(!"ffmpeg could not make the test media");
    }
    if (strncmp(dir, "/tmp/cutroom-fxtest.", 20) == 0) {
        (void)nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
    }
    return check_result("test_fxtools");
}
