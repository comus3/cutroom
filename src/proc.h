/* proc: running other programs (ffmpeg, ffprobe, workers) without a shell. */
#ifndef CR_PROC_H
#define CR_PROC_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "util.h"

/* An argument list being built. Strings are copied. */
struct cr_argv {
    char **v;
    size_t n;
    size_t cap;
    bool failed; /* out of memory while building */
};

void cr_argv_init(struct cr_argv *a);
void cr_argv_add(struct cr_argv *a, const char *arg);
__attribute__((format(printf, 2, 3))) void cr_argv_addf(struct cr_argv *a, const char *fmt, ...);
/* Several at once; the list ends with NULL. */
void cr_argv_adds(struct cr_argv *a, ...) __attribute__((sentinel));
void cr_argv_free(struct cr_argv *a);

/* Runs a program to its end with its standard output collected (to be freed; NULL = not wanted,
 * output goes to /dev/null). Standard error passes through unless quiet. false when it could not
 * run or did not exit with 0 (err holds the tail of what it said when quiet). */
bool cr_run(struct cr_argv *a, char **out, size_t *out_len, bool quiet, char err[CR_ERR]);

/* A running child with pipes to it. -1 = that end was not asked for. */
struct cr_child {
    pid_t pid;
    int in;  /* write here: its standard input */
    int out; /* read here: its standard output */
};

/* CR_QUIET drops its standard error, CR_SILENT its standard output too (when not piped). */
enum { CR_PIPE_IN = 1, CR_PIPE_OUT = 2, CR_QUIET = 4, CR_SILENT = 8 };

bool cr_spawn(struct cr_argv *a, int flags, struct cr_child *child, char err[CR_ERR]);
/* Closes what is still open and waits. true when it exited with 0. */
bool cr_finish(struct cr_child *child);
/* Exactly len bytes (false at the end of the stream or on an error). */
bool cr_read_full(int fd, void *buf, size_t len);
bool cr_write_full(int fd, const void *buf, size_t len);

/* Runs up to `jobs` of the given commands at a time, to the end of all of them. Calls done(i, ok)
 * as each finishes. Returns how many failed. */
size_t cr_run_pool(struct cr_argv *cmds, size_t count, size_t jobs, void (*done)(void *ctx, size_t i, bool ok),
                   void *ctx);

#endif
