#include "fxutil.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "bitstream.h"

void (*fx_ingest_hook)(const char *part_path) = NULL;

int fx_error(const char *fmt, ...)
{
    va_list ap;
    (void)fflush(stdout);
    (void)fputs("error: ", stderr);
    va_start(ap, fmt);
    (void)vfprintf(stderr, fmt, ap);
    va_end(ap);
    (void)fputc('\n', stderr);
    return 1;
}

void fx_ffmpeg_argv(struct cr_argv *a)
{
    cr_argv_adds(a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", (char *)NULL);
}

bool fx_filter_exists(const char *name)
{
    struct cr_argv a;
    char *text = NULL;
    char err[CR_ERR];
    char want[80];
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffmpeg", "-nostdin", "-hide_banner", "-filters", (char *)NULL);
    bool ok = cr_run(&a, &text, NULL, true, err);
    cr_argv_free(&a);
    if (!ok) {
        free(text);
        return false;
    }
    (void)snprintf(want, sizeof want, " %.60s ", name);
    bool found = strstr(text, want) != NULL;
    free(text);
    return found;
}

bool fx_probe_video(const char *path, const char *entries, char out[64])
{
    struct cr_argv a;
    char *text = NULL;
    char err[CR_ERR];
    out[0] = '\0';
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries", entries, "-of",
                 "csv=p=0", path, (char *)NULL);
    bool ok = cr_run(&a, &text, NULL, true, err);
    cr_argv_free(&a);
    if (!ok) {
        free(text);
        return false;
    }
    size_t n = strcspn(text, "\r\n");
    if (n >= 64) {
        n = 63;
    }
    memcpy(out, text, n);
    out[n] = '\0';
    free(text);
    return true;
}

bool fx_probe_rate(const char *path, char text[64], double *fps)
{
    if (!fx_probe_video(path, "stream=avg_frame_rate", text)) {
        return false;
    }
    char *end = NULL;
    double a = strtod(text, &end);
    double b = 1.0;
    if (end != NULL && *end == '/') {
        b = strtod(end + 1, NULL);
    }
    if (b <= 0.0 || a <= 0.0) {
        return false;
    }
    *fps = a / b;
    return true;
}

bool fx_part_name(const char *out, char part[CR_PATH])
{
    const char *slash = strrchr(out, '/');
    const char *dot = strrchr(out, '.');
    int w;
    if (dot == NULL || (slash != NULL && dot < slash) || dot == out || (slash != NULL && dot == slash + 1)) {
        w = snprintf(part, CR_PATH, "%s.part", out);
    } else {
        w = snprintf(part, CR_PATH, "%.*s.part%s", (int)(dot - out), out, dot);
    }
    return w > 0 && w < CR_PATH;
}

bool fx_ext_in(const char *name, const char *list)
{
    const char *dot = strrchr(name, '.');
    if (list == NULL) {
        return true;
    }
    if (dot == NULL || dot == name) {
        return false;
    }
    dot++;
    size_t len = strlen(dot);
    for (const char *p = list; *p != '\0';) {
        const char *comma = strchr(p, ',');
        size_t n = comma != NULL ? (size_t)(comma - p) : strlen(p);
        if (n > 0 && n == len && strncasecmp(p, dot, n) == 0) {
            return true;
        }
        p = comma != NULL ? comma + 1 : p + n;
    }
    return false;
}

bool fx_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

bool fx_split_cmd(const char *cmd, struct cr_argv *out, char err[CR_ERR])
{
    char tok[CR_PATH];
    size_t n = 0;
    bool in_tok = false;
    char quote = '\0';
    for (const char *p = cmd;; p++) {
        char c = *p;
        if (c == '\0') {
            if (quote != '\0') {
                return CR_FAIL(err, "command: unterminated %c quote", quote);
            }
            break;
        }
        bool literal = false;
        if (quote == '\'') {
            if (c == '\'') {
                quote = '\0';
                continue;
            }
            literal = true;
        } else if (quote == '"') {
            if (c == '"') {
                quote = '\0';
                continue;
            }
            if (c == '\\' && (p[1] == '"' || p[1] == '\\')) {
                c = *++p;
            }
            literal = true;
        } else if (c == '\'' || c == '"') {
            quote = c;
            in_tok = true;
            continue;
        } else if (c == '\\' && p[1] != '\0') {
            c = *++p;
            literal = true;
        } else if (c == ' ' || c == '\t' || c == '\n') {
            if (in_tok) {
                tok[n] = '\0';
                cr_argv_add(out, tok);
                n = 0;
                in_tok = false;
            }
            continue;
        } else {
            literal = true;
        }
        if (literal) {
            if (n + 1 >= sizeof tok) {
                return CR_FAIL(err, "command: an argument is longer than %zu bytes", sizeof tok - 1);
            }
            tok[n++] = c;
            in_tok = true;
        }
    }
    if (in_tok) {
        tok[n] = '\0';
        cr_argv_add(out, tok);
    }
    if (out->failed) {
        return CR_FAIL(err, "out of memory");
    }
    if (out->n == 0) {
        return CR_FAIL(err, "command: empty");
    }
    return true;
}

static int name_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

bool fx_list_dir(const char *dir, const char *exts, struct fx_names *out, char err[CR_ERR])
{
    out->name = NULL;
    out->count = 0;
    for (int pass = 0; pass < 2; pass++) {
        DIR *d = opendir(dir);
        if (d == NULL) {
            free(out->name);
            out->name = NULL;
            out->count = 0;
            return CR_FAIL(err, "%.300s: %s", dir, strerror(errno));
        }
        size_t k = 0;
        for (struct dirent *e = readdir(d); e != NULL; e = readdir(d)) {
            char full[CR_PATH];
            struct stat st;
            if (e->d_name[0] == '.' || !fx_ext_in(e->d_name, exts) || !cr_join(full, dir, e->d_name) ||
                stat(full, &st) != 0 || !S_ISREG(st.st_mode)) {
                continue;
            }
            if (pass == 1 && k < out->count) {
                (void)snprintf(out->name[k], sizeof out->name[k], "%s", e->d_name);
            }
            k++;
        }
        (void)closedir(d);
        if (pass == 0) {
            out->name = calloc(k > 0 ? k : 1, sizeof *out->name);
            if (out->name == NULL) {
                return CR_FAIL(err, "out of memory");
            }
            out->count = k;
        } else if (k != out->count) {
            free(out->name);
            out->name = NULL;
            out->count = 0;
            return CR_FAIL(err, "%.300s changed while it was listed", dir);
        }
    }
    qsort(out->name, out->count, sizeof *out->name, name_cmp);
    return true;
}

static pid_t start_logged(struct cr_argv *cmd, const char *log)
{
    pid_t pid = fork();
    if (pid == 0) {
        int null = open("/dev/null", O_RDWR);
        int errfd = log != NULL ? open(log, O_WRONLY | O_CREAT | O_TRUNC, 0644) : null;
        if (null >= 0) {
            (void)dup2(null, STDIN_FILENO);
            (void)dup2(null, STDOUT_FILENO);
        }
        if (errfd >= 0) {
            (void)dup2(errfd, STDERR_FILENO);
        }
        execvp(cmd->v[0], cmd->v);
        _exit(127);
    }
    return pid;
}

size_t fx_pool(struct cr_argv *cmds, const char *const *logs, size_t count, size_t jobs,
               void (*done)(void *ctx, size_t i, bool ok), void *ctx)
{
    size_t failed = 0;
    size_t next = 0;
    size_t running = 0;
    pid_t *pids = calloc(count > 0 ? count : 1, sizeof *pids);
    if (pids == NULL) {
        return count;
    }
    if (jobs == 0) {
        jobs = 1;
    }
    (void)fflush(stdout);
    (void)fflush(stderr);
    while (next < count || running > 0) {
        while (next < count && running < jobs) {
            pid_t pid = cmds[next].failed ? -1 : start_logged(&cmds[next], logs != NULL ? logs[next] : NULL);
            if (pid > 0) {
                pids[next] = pid;
                running++;
            } else {
                failed++;
                if (done != NULL) {
                    done(ctx, next, false);
                }
            }
            next++;
        }
        if (running == 0) {
            continue;
        }
        int status = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        for (size_t i = 0; i < next; i++) {
            if (pids[i] == pid) {
                bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                pids[i] = 0;
                running--;
                failed += ok ? 0U : 1U;
                if (done != NULL) {
                    done(ctx, i, ok);
                }
                break;
            }
        }
    }
    free(pids);
    return failed;
}

char *fx_tail_of(const char *path, size_t max)
{
    char err[CR_ERR];
    size_t len = 0;
    char *text = cr_read_file(path, &len, err);
    if (text == NULL) {
        return calloc(1, 1);
    }
    if (len > max) {
        memmove(text, text + (len - max), max);
        text[max] = '\0';
    }
    return text;
}

/* ---- stream rot ---- */

bool fx_rot_plan_make(struct cr_rng *rng, const struct cr_curve *level, double starve_from, double fps,
                      size_t frames, struct fx_rot_plan *plan)
{
    memset(plan, 0, sizeof *plan);
    plan->frames = frames;
    plan->mult = malloc((frames > 0 ? frames : 1) * sizeof *plan->mult);
    if (plan->mult == NULL) {
        return false;
    }
    for (size_t i = 0; i < frames; i++) {
        plan->mult[i] = 1.0F;
    }
    /* Dips: the stream is clean most of the time; at irregular moments the connection drops for
     * half a second to a couple of seconds, the encoder gets almost no bits and the picture
     * collapses into blocks, then it recovers by itself. Deeper and more often as the level
     * rises, but the calm between two dips is always longer than a dip. */
    size_t k = (size_t)(cr_rng_range(rng, 1.0, 4.0) * fps);
    while (k < frames) {
        double l = cr_curve_at(level, (double)k / fps);
        size_t ln = (size_t)(cr_rng_range(rng, 0.5, 1.0 + 1.6 * l) * fps);
        float m = (float)(cr_rng_range(rng, 0.03, 0.14) * (1.3 - l));
        for (size_t i = k; i < k + ln && i < frames; i++) {
            plan->mult[i] = m;
        }
        plan->dips++;
        k += ln + (size_t)(cr_rng_range(rng, 2.0, 9.0) * (1.25 - 0.8 * l) * fps);
        if (ln == 0 && k == 0) {
            k = 1;
        }
    }
    /* from starve_from on the stream is starved all the time, one budget per second */
    if (starve_from >= 0.0) {
        size_t sec = (size_t)(fps + 0.5);
        if (sec == 0) {
            sec = 1;
        }
        for (size_t s = 0; s < frames; s += sec) {
            double t = (double)s / fps;
            if (t >= starve_from) {
                double l = cr_curve_at(level, t);
                float m = (float)(0.30 * fmax(0.03, 1.0 - 0.97 * pow(l, 0.6)));
                for (size_t i = s; i < s + sec && i < frames; i++) {
                    plan->mult[i] = m;
                }
            }
        }
    }
    /* zones: one per run of equal budget that is below 1 */
    size_t runs = 0;
    for (size_t i = 0; i < frames; i++) {
        if ((i == 0 || plan->mult[i] != plan->mult[i - 1]) && plan->mult[i] < 0.999F) {
            runs++;
        }
    }
    plan->zones = malloc(runs * 48 + 1);
    if (plan->zones == NULL) {
        fx_rot_plan_free(plan);
        return false;
    }
    char *z = plan->zones;
    size_t room = runs * 48 + 1;
    z[0] = '\0';
    for (size_t a = 0; a < frames;) {
        size_t b = a + 1;
        while (b < frames && plan->mult[b] == plan->mult[a]) {
            b++;
        }
        if (plan->mult[a] < 0.999F) {
            int w = snprintf(z, room, "%s%zu,%zu,b=%.3f", z == plan->zones ? "" : "/", a, b - 1,
                             (double)plan->mult[a]);
            if (w < 0 || (size_t)w >= room) {
                fx_rot_plan_free(plan);
                return false;
            }
            z += w;
            room -= (size_t)w;
        }
        a = b;
    }
    /* keyframes at irregular moments */
    double span = (double)frames / fps;
    size_t cap = frames + 2; /* keys are 3 s apart or more: never more than frames */
    plan->keys = malloc(cap * sizeof *plan->keys);
    if (plan->keys == NULL) {
        fx_rot_plan_free(plan);
        return false;
    }
    double t = cr_rng_range(rng, 2.0, 6.0);
    while (t < span && plan->key_count < cap) {
        plan->keys[plan->key_count++] = t;
        t += cr_rng_range(rng, 3.0, 11.0);
    }
    return true;
}

void fx_rot_plan_free(struct fx_rot_plan *plan)
{
    free(plan->mult);
    free(plan->zones);
    free(plan->keys);
    memset(plan, 0, sizeof *plan);
}

char *fx_rot_keys_text(const struct fx_rot_plan *plan)
{
    size_t room = plan->key_count * 24 + 8;
    char *text = malloc(room);
    if (text == NULL) {
        return NULL;
    }
    size_t at = 0;
    text[0] = '\0';
    for (size_t i = 0; i < plan->key_count; i++) {
        int w = snprintf(text + at, room - at, "%s%.3f", i > 0 ? "," : "", plan->keys[i]);
        if (w < 0 || (size_t)w >= room - at) {
            break;
        }
        at += (size_t)w;
    }
    if (plan->key_count == 0) {
        (void)snprintf(text, room, "9999");
    }
    return text;
}

size_t fx_rot_damage(struct cr_rng *rng, uint8_t *vop, size_t len, int type, double level, bool starved)
{
    if (type != CR_VOP_P || len <= 400) {
        return 0;
    }
    double p = starved ? 0.004 + 0.060 * level : 0.003 + 0.030 * level;
    if (cr_rng_unit(rng) >= p) {
        return 0;
    }
    size_t hits = 1 + cr_rng_index(rng, 3 + (size_t)(5.0 * level));
    size_t lo = (size_t)((double)len * 0.08);
    for (size_t i = 0; i < hits; i++) {
        size_t q = lo + cr_rng_index(rng, len - 8 - lo);
        vop[q] ^= (uint8_t)(1 + cr_rng_index(rng, 254));
    }
    return hits;
}
