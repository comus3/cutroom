/* cutroom ingest: new clips from a mounted camera card into dated folders, verified byte by byte. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "fxutil.h"
#include "tools.h"

#define BLOCK (1U << 20)

/* A calendar day as a comparable number: year * 10000 + month * 100 + day. */
static long day_of(time_t t)
{
    struct tm tm;
    if (localtime_r(&t, &tm) == NULL) {
        return 0;
    }
    return (long)(tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

static bool parse_day(const char *text, long *day)
{
    int y = 0;
    int m = 0;
    int d = 0;
    char tail = '\0';
    if (sscanf(text, "%4d-%2d-%2d%c", &y, &m, &d, &tail) != 3 || m < 1 || m > 12 || d < 1 || d > 31 || y < 1970) {
        return false;
    }
    *day = (long)y * 10000 + m * 100 + d;
    return true;
}

/* Reads until the buffer is full or the file ends; the count, or -1 on an error. */
static ssize_t read_block(int fd, unsigned char *buf, size_t size)
{
    size_t got = 0;
    while (got < size) {
        ssize_t n = read(fd, buf + got, size - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return -1;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    return (ssize_t)got;
}

static bool same_bytes(const char *a, const char *b, unsigned char *buf_a, unsigned char *buf_b)
{
    int fa = open(a, O_RDONLY | O_CLOEXEC);
    int fb = open(b, O_RDONLY | O_CLOEXEC);
    bool same = fa >= 0 && fb >= 0;
    while (same) {
        ssize_t ra = read_block(fa, buf_a, BLOCK);
        ssize_t rb = read_block(fb, buf_b, BLOCK);
        if (ra < 0 || ra != rb || memcmp(buf_a, buf_b, (size_t)ra) != 0) {
            same = false;
        } else if (ra == 0) {
            break;
        }
    }
    if (fa >= 0) {
        (void)close(fa);
    }
    if (fb >= 0) {
        (void)close(fb);
    }
    return same;
}

/* Copies src to part, keeping the modification time. */
static bool copy_file(const char *src, const struct stat *st, const char *part, unsigned char *buf, char err[CR_ERR])
{
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        return CR_FAIL(err, "%.300s: %s", src, strerror(errno));
    }
    (void)unlink(part);
    int out = open(part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out < 0) {
        (void)close(in);
        return CR_FAIL(err, "%.300s: %s", part, strerror(errno));
    }
    bool ok = true;
    for (;;) {
        ssize_t n = read(in, buf, BLOCK);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            ok = CR_FAIL(err, "%.300s: read failed: %s", src, strerror(errno));
            break;
        }
        if (n == 0) {
            break;
        }
        if (!cr_write_full(out, buf, (size_t)n)) {
            ok = CR_FAIL(err, "%.300s: write failed: %s", part, strerror(errno));
            break;
        }
    }
    if (ok) {
        struct timespec times[2] = {st->st_atim, st->st_mtim};
        (void)futimens(out, times);
        if (fsync(out) != 0) {
            ok = CR_FAIL(err, "%.300s: sync failed: %s", part, strerror(errno));
        }
    }
    (void)close(in);
    if (close(out) != 0 && ok) {
        ok = CR_FAIL(err, "%.300s: close failed: %s", part, strerror(errno));
    }
    if (!ok) {
        (void)unlink(part);
    }
    return ok;
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char src[CR_PATH];
    char dest[CR_PATH];
    long since = day_of(time(NULL));
    if (cr_arg_given(args, "since") && !parse_day(cr_arg(args, "since"), &since)) {
        return fx_error("--since wants a date like 2026-05-31, not '%.40s'", cr_arg(args, "since"));
    }
    cr_expand(cr_arg(args, "src"), src);
    cr_expand(cr_arg(args, "to"), dest);
    if (!fx_is_dir(src)) {
        return fx_error("%.300s is not a directory", src);
    }
    struct fx_names names;
    if (!fx_list_dir(src, cr_arg(args, "ext"), &names, err)) {
        return fx_error("%s", err);
    }
    unsigned char *buf = malloc(2U * BLOCK);
    if (buf == NULL) {
        free(names.name);
        return fx_error("out of memory");
    }
    size_t copied = 0;
    size_t seen = 0;
    int status = 0;
    for (size_t i = 0; i < names.count && status == 0; i++) {
        char from[CR_PATH];
        struct stat st;
        if (!cr_join(from, src, names.name[i]) || stat(from, &st) != 0) {
            continue;
        }
        long day = day_of(st.st_mtime);
        if (day < since) {
            continue;
        }
        seen++;
        char folder[CR_PATH];
        char target[CR_PATH];
        char part[CR_PATH];
        char dayname[48];
        (void)snprintf(dayname, sizeof dayname, "%04ld-%02ld-%02ld", day / 10000, day / 100 % 100, day % 100);
        char partname[300];
        (void)snprintf(partname, sizeof partname, "%.250s.part", names.name[i]);
        if (!cr_join(folder, dest, dayname) || !cr_join(target, folder, names.name[i]) ||
            !cr_join(part, folder, partname)) {
            status = fx_error("path too long for %.80s", names.name[i]);
            break;
        }
        int64_t have = cr_file_size(target);
        if (have == (int64_t)st.st_size) {
            continue;
        }
        if (!cr_mkdirs(folder)) {
            status = fx_error("cannot create %.300s", folder);
            break;
        }
        if (!copy_file(from, &st, part, buf, err)) {
            status = fx_error("%s", err);
            break;
        }
        if (fx_ingest_hook != NULL) {
            fx_ingest_hook(part);
        }
        if (!same_bytes(from, part, buf, buf + BLOCK)) {
            (void)unlink(part);
            status = fx_error("verify failed for %s: the copy differs from the card, it was deleted", names.name[i]);
            break;
        }
        if (rename(part, target) != 0) {
            (void)unlink(part);
            status = fx_error("cannot rename into %.300s: %s", target, strerror(errno));
            break;
        }
        copied++;
        (void)printf("copied %s -> %s/ (%.0f MB)\n", names.name[i], dayname, (double)st.st_size / 1e6);
        cr_progress(i + 1, names.count);
    }
    cr_progress_end();
    free(buf);
    free(names.name);
    if (status != 0) {
        return status;
    }
    (void)printf("%zu new clip(s), %zu already there\n", copied, seen - copied);
    (void)printf("done %s\n", dest);
    return 0;
}

static const struct cr_param params[] = {
    {"src", CR_K_DIR, true, true, NULL, NULL, "the folder with the clips (a camera card the user has mounted)"},
    {"to", CR_K_DIR, false, false, "~/Videos/rushes", NULL, "where the dated folders go"},
    {"since", CR_K_TEXT, false, false, NULL, NULL, "only clips from this day on, YYYY-MM-DD (default: today)"},
    {"ext", CR_K_TEXT, false, false, "mts,mp4,mov,m2ts", NULL, "file extensions to take, comma separated"},
};

const struct cr_tool cr_tool_ingest = {
    .name = "ingest",
    .group = "Footage",
    .summary = "Copy new clips from a mounted card into dated folders, verified byte for byte",
    .details = "Each clip goes to TO/<day it was filmed>/ (the file's modification date). A clip already\n"
               "there with the same size is skipped. The copy is made as NAME.part, compared byte for byte\n"
               "with the original and only then renamed; a difference deletes the part and stops. The card\n"
               "is only read, never mounted, changed or emptied.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
