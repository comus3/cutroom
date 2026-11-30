#include "jobs.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

void cr_jobs_init(struct cr_jobs *jobs, const char *log_dir)
{
    memset(jobs, 0, sizeof *jobs);
    jobs->next_id = 1;
    (void)snprintf(jobs->log_dir, sizeof jobs->log_dir, "%s", log_dir);
    for (size_t i = 0; i < CR_MAX_JOBS; i++) {
        jobs->v[i].fd = -1;
    }
}

static void job_clear(struct cr_job *job)
{
    cr_argv_free(&job->argv);
    if (job->log != NULL) {
        (void)fclose(job->log);
    }
    if (job->fd >= 0) {
        (void)close(job->fd);
    }
    memset(job, 0, sizeof *job);
    job->fd = -1;
}

struct cr_job *cr_jobs_add(struct cr_jobs *jobs, const char *title, struct cr_argv *argv)
{
    if (jobs->n == CR_MAX_JOBS) {
        /* make room by forgetting the oldest finished job */
        for (size_t i = 0; i < jobs->n; i++) {
            if (jobs->v[i].state != CR_JOB_WAITING && jobs->v[i].state != CR_JOB_RUNNING) {
                job_clear(&jobs->v[i]);
                memmove(&jobs->v[i], &jobs->v[i + 1], (jobs->n - i - 1) * sizeof jobs->v[0]);
                jobs->n--;
                memset(&jobs->v[jobs->n], 0, sizeof jobs->v[0]);
                jobs->v[jobs->n].fd = -1;
                break;
            }
        }
    }
    if (jobs->n == CR_MAX_JOBS || argv->failed || argv->n == 0) {
        return NULL;
    }
    struct cr_job *job = &jobs->v[jobs->n++];
    memset(job, 0, sizeof *job);
    job->fd = -1;
    job->id = jobs->next_id++;
    job->state = CR_JOB_WAITING;
    job->argv = *argv;
    memset(argv, 0, sizeof *argv);
    (void)snprintf(job->title, sizeof job->title, "%s", title);
    size_t w = 0;
    for (size_t i = 1; i < job->argv.n && w + 1 < sizeof job->command; i++) {
        const char *a = job->argv.v[i];
        bool quote = a[0] == '\0' || strpbrk(a, " \t'\"") != NULL;
        int n = snprintf(job->command + w, sizeof job->command - w, quote ? "%s'%s'" : "%s%s", i > 1 ? " " : "", a);
        if (n < 0 || (size_t)n >= sizeof job->command - w) {
            break;
        }
        w += (size_t)n;
    }
    return job;
}

void cr_job_line(struct cr_job *job, const char *line)
{
    if (strncmp(line, "@progress ", 10) == 0) {
        char *end = NULL;
        unsigned long long done = strtoull(line + 10, &end, 10);
        unsigned long long total = end != NULL ? strtoull(end, NULL, 10) : 0;
        job->done = (size_t)done;
        job->total = (size_t)total;
        return;
    }
    if (line[0] != '\0') {
        /* once a job said what went wrong, that stays on show */
        if (strncmp(job->last, "error:", 6) != 0) {
            (void)snprintf(job->last, sizeof job->last, "%s", line);
        }
        if (job->log != NULL) {
            (void)fprintf(job->log, "%s\n", line);
            (void)fflush(job->log);
        }
    }
}

static bool job_start(struct cr_jobs *jobs, struct cr_job *job)
{
    int out[2];
    char name[64];
    (void)cr_mkdirs(jobs->log_dir);
    (void)snprintf(name, sizeof name, "job-%03d-%.40s.log", job->id, job->title);
    if (cr_join(job->log_path, jobs->log_dir, name)) {
        job->log = fopen(job->log_path, "w");
    }
    if (job->log != NULL) {
        (void)fprintf(job->log, "$ cutroom %s\n", job->command);
        (void)fflush(job->log);
    }
    job->started = cr_now();
    if (pipe2(out, O_CLOEXEC) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid == 0) {
        /* its own process group: stopping the job stops everything it started */
        (void)setpgid(0, 0);
        int null = open("/dev/null", O_RDONLY);
        if (null >= 0) {
            (void)dup2(null, STDIN_FILENO);
        }
        (void)dup2(out[1], STDOUT_FILENO);
        (void)dup2(out[1], STDERR_FILENO);
        (void)signal(SIGPIPE, SIG_DFL);
        (void)signal(SIGINT, SIG_DFL);
        execvp(job->argv.v[0], job->argv.v);
        _exit(127);
    }
    (void)close(out[1]);
    if (pid < 0) {
        (void)close(out[0]);
        return false;
    }
    (void)setpgid(pid, pid); /* also from this side: no window in which a cancel misses the group */
    (void)fcntl(out[0], F_SETFL, O_NONBLOCK);
    job->pid = pid;
    job->fd = out[0];
    job->state = CR_JOB_RUNNING;
    return true;
}

/* Reads what is waiting; true at the end of the stream. */
static bool job_read(struct cr_job *job, bool *changed)
{
    char buf[4096];
    for (;;) {
        ssize_t n = read(job->fd, buf, sizeof buf);
        if (n < 0) {
            return errno != EAGAIN && errno != EINTR;
        }
        if (n == 0) {
            return true;
        }
        *changed = true;
        for (ssize_t i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\n' || c == '\r') {
                job->partial[job->partial_len] = '\0';
                cr_job_line(job, job->partial);
                job->partial_len = 0;
            } else if (job->partial_len + 1 < sizeof job->partial && (unsigned char)c >= 0x20) {
                job->partial[job->partial_len++] = c;
            }
        }
    }
}

static void job_end(struct cr_job *job, int status)
{
    if (job->partial_len > 0) {
        job->partial[job->partial_len] = '\0';
        cr_job_line(job, job->partial);
        job->partial_len = 0;
    }
    if (job->state != CR_JOB_CANCELLED) {
        job->state = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? CR_JOB_DONE : CR_JOB_FAILED;
    }
    if (job->state == CR_JOB_FAILED && WIFSIGNALED(status)) {
        (void)snprintf(job->last, sizeof job->last, "ended by signal %d%s", WTERMSIG(status),
                       WTERMSIG(status) == SIGKILL ? " (out of memory under its ceiling?)" : "");
    } else if (job->state == CR_JOB_FAILED && WIFEXITED(status) && WEXITSTATUS(status) == 127) {
        (void)snprintf(job->last, sizeof job->last, "the program could not be started");
    }
    job->ended = cr_now();
    job->pid = 0;
    (void)close(job->fd);
    job->fd = -1;
    if (job->log != NULL) {
        (void)fprintf(job->log, "[%s after %.1f s]\n",
                      job->state == CR_JOB_DONE ? "done" : job->state == CR_JOB_CANCELLED ? "cancelled" : "FAILED",
                      job->ended - job->started);
        (void)fclose(job->log);
        job->log = NULL;
    }
}

bool cr_jobs_pump(struct cr_jobs *jobs)
{
    bool changed = false;
    struct cr_job *running = NULL;
    for (size_t i = 0; i < jobs->n; i++) {
        if (jobs->v[i].state == CR_JOB_RUNNING || (jobs->v[i].state == CR_JOB_CANCELLED && jobs->v[i].pid > 0)) {
            running = &jobs->v[i];
        }
    }
    if (running != NULL) {
        bool eof = job_read(running, &changed);
        int status = 0;
        if (eof && waitpid(running->pid, &status, 0) == running->pid) {
            job_end(running, status);
            running = NULL;
            changed = true;
        }
    }
    for (size_t i = 0; running == NULL && i < jobs->n; i++) {
        if (jobs->v[i].state == CR_JOB_WAITING) {
            running = &jobs->v[i];
            if (!job_start(jobs, running)) {
                running->state = CR_JOB_FAILED;
                (void)snprintf(running->last, sizeof running->last, "could not be started");
                running = NULL;
            }
            changed = true;
        }
    }
    return changed;
}

int cr_jobs_fd(const struct cr_jobs *jobs)
{
    for (size_t i = 0; i < jobs->n; i++) {
        if (jobs->v[i].fd >= 0) {
            return jobs->v[i].fd;
        }
    }
    return -1;
}

void cr_jobs_cancel(struct cr_jobs *jobs, struct cr_job *job)
{
    (void)jobs;
    if (job->state == CR_JOB_WAITING) {
        job->state = CR_JOB_CANCELLED;
        (void)snprintf(job->last, sizeof job->last, "cancelled before it started");
    } else if (job->state == CR_JOB_RUNNING && job->pid > 0) {
        job->state = CR_JOB_CANCELLED;
        (void)kill(-job->pid, SIGTERM);
    }
}

size_t cr_jobs_count(const struct cr_jobs *jobs, enum cr_job_state state)
{
    size_t n = 0;
    for (size_t i = 0; i < jobs->n; i++) {
        n += jobs->v[i].state == state ? 1U : 0U;
    }
    return n;
}

void cr_jobs_shutdown(struct cr_jobs *jobs)
{
    for (size_t i = 0; i < jobs->n; i++) {
        struct cr_job *job = &jobs->v[i];
        if (job->pid > 0) {
            int status = 0;
            (void)kill(-job->pid, SIGTERM);
            (void)waitpid(job->pid, &status, 0);
            job->pid = 0;
        }
        job_clear(job);
    }
    jobs->n = 0;
}
