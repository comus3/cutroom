#include "proc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void cr_argv_init(struct cr_argv *a)
{
    memset(a, 0, sizeof *a);
}

void cr_argv_add(struct cr_argv *a, const char *arg)
{
    if (a->n + 2 > a->cap) {
        size_t cap = a->cap == 0 ? 32 : a->cap * 2;
        char **v = realloc(a->v, cap * sizeof *v);
        if (v == NULL) {
            a->failed = true;
            return;
        }
        a->v = v;
        a->cap = cap;
    }
    char *copy = strdup(arg);
    if (copy == NULL) {
        a->failed = true;
        return;
    }
    a->v[a->n++] = copy;
    a->v[a->n] = NULL;
}

void cr_argv_addf(struct cr_argv *a, const char *fmt, ...)
{
    char text[CR_PATH + 256];
    va_list ap;
    va_start(ap, fmt);
    int w = vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    if (w < 0 || (size_t)w >= sizeof text) {
        a->failed = true;
        return;
    }
    cr_argv_add(a, text);
}

void cr_argv_adds(struct cr_argv *a, ...)
{
    va_list ap;
    va_start(ap, a);
    for (const char *s = va_arg(ap, const char *); s != NULL; s = va_arg(ap, const char *)) {
        cr_argv_add(a, s);
    }
    va_end(ap);
}

void cr_argv_free(struct cr_argv *a)
{
    for (size_t i = 0; i < a->n; i++) {
        free(a->v[i]);
    }
    free(a->v);
    memset(a, 0, sizeof *a);
}

static void child_exec(struct cr_argv *a, int in, int out, int errfd)
{
    if (in >= 0) {
        (void)dup2(in, STDIN_FILENO);
    }
    if (out >= 0) {
        (void)dup2(out, STDOUT_FILENO);
    }
    if (errfd >= 0) {
        (void)dup2(errfd, STDERR_FILENO);
    }
    (void)signal(SIGPIPE, SIG_DFL);
    execvp(a->v[0], a->v);
    _exit(127);
}

bool cr_spawn(struct cr_argv *a, int flags, struct cr_child *child, char err[CR_ERR])
{
    int to[2] = {-1, -1};
    int from[2] = {-1, -1};
    child->pid = -1;
    child->in = child->out = -1;
    if (a->failed || a->n == 0) {
        return CR_FAIL(err, "out of memory building a command");
    }
    if (((flags & CR_PIPE_IN) != 0 && pipe2(to, O_CLOEXEC) != 0) ||
        ((flags & CR_PIPE_OUT) != 0 && pipe2(from, O_CLOEXEC) != 0)) {
        if (to[0] >= 0) {
            (void)close(to[0]);
            (void)close(to[1]);
        }
        return CR_FAIL(err, "pipe: %s", strerror(errno));
    }
    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    pid_t pid = fork();
    if (pid == 0) {
        child_exec(a, (flags & CR_PIPE_IN) != 0 ? to[0] : null, (flags & CR_PIPE_OUT) != 0 ? from[1] : (flags & CR_SILENT) != 0 ? null : -1,
                   (flags & CR_QUIET) != 0 ? null : -1);
    }
    if (null >= 0) {
        (void)close(null);
    }
    if (to[0] >= 0) {
        (void)close(to[0]);
    }
    if (from[1] >= 0) {
        (void)close(from[1]);
    }
    if (pid < 0) {
        if (to[1] >= 0) {
            (void)close(to[1]);
        }
        if (from[0] >= 0) {
            (void)close(from[0]);
        }
        return CR_FAIL(err, "fork: %s", strerror(errno));
    }
    child->pid = pid;
    child->in = to[1];
    child->out = from[0];
    return true;
}

bool cr_finish(struct cr_child *child)
{
    int status = 0;
    if (child->in >= 0) {
        (void)close(child->in);
        child->in = -1;
    }
    if (child->out >= 0) {
        (void)close(child->out);
        child->out = -1;
    }
    if (child->pid <= 0) {
        return false;
    }
    while (waitpid(child->pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    child->pid = -1;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool cr_read_full(int fd, void *buf, size_t len)
{
    char *p = buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool cr_write_full(int fd, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool cr_run(struct cr_argv *a, char **out, size_t *out_len, bool quiet, char err[CR_ERR])
{
    struct cr_child c;
    if (out != NULL) {
        *out = NULL;
    }
    if (out_len != NULL) {
        *out_len = 0;
    }
    if (!cr_spawn(a, (out != NULL ? CR_PIPE_OUT : 0) | (quiet ? CR_QUIET : 0), &c, err)) {
        return false;
    }
    char *data = NULL;
    size_t n = 0;
    size_t cap = 0;
    bool oom = false;
    while (out != NULL) {
        if (n + 65536 + 1 > cap) {
            cap = cap == 0 ? 1 << 17 : cap * 2;
            char *bigger = realloc(data, cap);
            if (bigger == NULL) {
                oom = true;
                break;
            }
            data = bigger;
        }
        ssize_t got = read(c.out, data + n, 65536);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        n += (size_t)got;
    }
    bool ok = cr_finish(&c) && !oom;
    if (!ok) {
        free(data);
        return CR_FAIL(err, "%.200s failed", a->v[0]);
    }
    if (out != NULL) {
        if (data == NULL) {
            data = calloc(1, 1);
        } else {
            data[n] = '\0';
        }
        *out = data;
        if (data == NULL) {
            return CR_FAIL(err, "out of memory");
        }
    }
    if (out_len != NULL) {
        *out_len = n;
    }
    return true;
}

size_t cr_run_pool(struct cr_argv *cmds, size_t count, size_t jobs, void (*done)(void *ctx, size_t i, bool ok),
                   void *ctx)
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
    while (next < count || running > 0) {
        while (next < count && running < jobs) {
            struct cr_child c;
            char err[CR_ERR];
            if (cr_spawn(&cmds[next], CR_QUIET | CR_SILENT, &c, err)) {
                pids[next] = c.pid;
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
