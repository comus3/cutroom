/* workers: the Python tools (models, OpenCV looks, fetchers) described by workers/manifest.json.
 * Each becomes a tool like the built-in ones, so the command line and the terminal UI treat
 * them the same:  cutroom worker NAME [args]  runs the script with the right Python. */
#ifndef CR_WORKERS_H
#define CR_WORKERS_H

#include <stdbool.h>
#include <stddef.h>

#include "tools.h"
#include "util.h"

struct cr_worker {
    struct cr_tool tool; /* run is NULL: a worker is started with cr_worker_command */
    const char *script;
    const char *env;     /* "vision", "gen" or "none": which Python it needs */
    bool gpu;
};

struct cr_workers {
    struct cr_worker *v;
    size_t n;
    char dir[CR_PATH]; /* where the scripts are */
    void *owner;       /* the parsed manifest the strings point into */
    char **texts;      /* strings made for the tools (defaults, choices) */
    size_t text_count;
    struct cr_param *params;
};

/* The workers directory: $CUTROOM_WORKERS, else "workers" next to the program. */
bool cr_workers_dir(char out[CR_PATH]);
/* false with a reason when there is no readable manifest (the toolbox works without workers). */
bool cr_workers_load(struct cr_workers *out, char err[CR_ERR]);
void cr_workers_free(struct cr_workers *w);
const struct cr_worker *cr_worker_find(const struct cr_workers *w, const char *name);

/* The Python a worker runs with: $CUTROOM_PYTHON_VISION / $CUTROOM_PYTHON_GEN, else the line
 * "vision = /path/to/python" (or "gen = ...") of ~/.config/cutroom/python, else python3. */
void cr_worker_python(const char *env, char out[CR_PATH]);

#endif
