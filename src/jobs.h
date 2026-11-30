/* jobs: the queue behind the terminal UI. One job runs at a time, in the order they were added
 * (heavy tools must not pile up on the machine); its output is kept in a log file and watched for
 * "@progress done total" lines. */
#ifndef CR_JOBS_H
#define CR_JOBS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#include "proc.h"
#include "util.h"

enum cr_job_state { CR_JOB_WAITING, CR_JOB_RUNNING, CR_JOB_DONE, CR_JOB_FAILED, CR_JOB_CANCELLED };

struct cr_job {
    int id;
    char title[64];
    char command[512]; /* as a person would type it */
    struct cr_argv argv;
    enum cr_job_state state;
    pid_t pid;
    int fd;            /* its output, -1 when not running */
    size_t done, total; /* from @progress; total 0 = unknown */
    char last[256];    /* the last line it said */
    char partial[512]; /* a line still arriving */
    size_t partial_len;
    char log_path[CR_PATH];
    FILE *log;
    double started, ended;
};

#define CR_MAX_JOBS 64

struct cr_jobs {
    struct cr_job v[CR_MAX_JOBS];
    size_t n;
    int next_id;
    char log_dir[CR_PATH];
};

void cr_jobs_init(struct cr_jobs *jobs, const char *log_dir);
/* Takes the argument list (it is emptied). NULL when the queue is full. */
struct cr_job *cr_jobs_add(struct cr_jobs *jobs, const char *title, struct cr_argv *argv);
/* Starts the next waiting job when nothing runs, reads what the running one said, notices its
 * end. true when something changed (redraw). */
bool cr_jobs_pump(struct cr_jobs *jobs);
/* The running job's output descriptor to wait on, or -1. */
int cr_jobs_fd(const struct cr_jobs *jobs);
/* A waiting job is dropped; a running one is asked to stop (its whole process group). */
void cr_jobs_cancel(struct cr_jobs *jobs, struct cr_job *job);
size_t cr_jobs_count(const struct cr_jobs *jobs, enum cr_job_state state);
/* Stops what runs and forgets everything (on leaving the UI). */
void cr_jobs_shutdown(struct cr_jobs *jobs);

/* One line a job said: updates progress or the last line. Pure (for the tests). */
void cr_job_line(struct cr_job *job, const char *line);

#endif
