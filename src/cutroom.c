/* cutroom: a video-making toolbox for the terminal.
 *
 *   cutroom                    the terminal UI (in the current directory = the project)
 *   cutroom TOOL [args]        one tool, directly
 *   cutroom TOOL --help        its arguments
 *   cutroom list               every tool, one line each
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tools.h"
#include "tui.h"
#include "workers.h"

/* A heavy tool runs inside a systemd scope with a hard memory ceiling: if it ever grows past it,
 * the kernel ends this job only and the desktop is never starved. The tool re-executes itself
 * inside the scope once. */
static void enter_cap(const struct cr_tool *tool, char **argv)
{
    const char *cap = getenv("CUTROOM_MEM_CAP");
    const char *off = getenv("CUTROOM_NO_CAP");
    if (tool->mem_cap == NULL || getenv("CUTROOM_CAPPED") != NULL || (off != NULL && strcmp(off, "1") == 0)) {
        return;
    }
    if (access("/usr/bin/systemd-run", X_OK) != 0 || getenv("XDG_RUNTIME_DIR") == NULL) {
        (void)fprintf(stderr, "cutroom: no systemd user session: %s runs without a memory ceiling\n", tool->name);
        return;
    }
    char limit[64];
    (void)snprintf(limit, sizeof limit, "MemoryMax=%.40s", cap != NULL && cap[0] != '\0' ? cap : tool->mem_cap);
    size_t argc = 0;
    while (argv[argc] != NULL) {
        argc++;
    }
    const char *head[] = {"systemd-run", "--user", "--scope", "-q", "-p", limit, "-p",
                          "MemorySwapMax=0", "-p", "CPUWeight=20", "--", "/proc/self/exe"};
    size_t head_count = sizeof head / sizeof head[0];
    char **next = calloc(head_count + argc + 1, sizeof *next);
    char self[CR_PATH];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (next == NULL || n <= 0) {
        free(next);
        return;
    }
    self[n] = '\0';
    for (size_t i = 0; i < head_count; i++) {
        next[i] = strdup(head[i]);
    }
    free(next[head_count - 1]);
    next[head_count - 1] = strdup(self);
    for (size_t i = 1; i < argc; i++) {
        next[head_count + i - 1] = argv[i];
    }
    (void)setenv("CUTROOM_CAPPED", "1", 1);
    execvp("systemd-run", next);
    /* could not start it: run uncapped rather than not at all, and say so */
    (void)unsetenv("CUTROOM_CAPPED");
    (void)fprintf(stderr, "cutroom: systemd-run did not start: %s runs without a memory ceiling\n", tool->name);
}

static int list_tools(void)
{
    const char *group = "";
    for (size_t i = 0; i < cr_tool_count; i++) {
        if (strcmp(group, cr_tools[i]->group) != 0) {
            group = cr_tools[i]->group;
            (void)printf("%s\n", group);
        }
        (void)printf("  %-10s %s\n", cr_tools[i]->name, cr_tools[i]->summary);
    }
    static struct cr_workers workers;
    char err[CR_ERR];
    if (cr_workers_load(&workers, err)) {
        (void)printf("Python workers (cutroom worker NAME)\n");
        for (size_t i = 0; i < workers.n; i++) {
            (void)printf("  %-10s %s\n", workers.v[i].tool.name, workers.v[i].tool.summary);
        }
        cr_workers_free(&workers);
    }
    return 0;
}

/* cutroom worker NAME [args]: a Python tool, checked against its description, under its memory
 * ceiling, with the Python its environment names. */
static int run_worker(int argc, char **argv)
{
    static struct cr_workers workers;
    char err[CR_ERR] = "";
    if (!cr_workers_load(&workers, err)) {
        (void)fprintf(stderr, "cutroom: no workers: %s\n", err);
        return 2;
    }
    if (argc < 3 || strcmp(argv[2], "--help") == 0) {
        (void)printf("usage: cutroom worker NAME [args]   (cutroom worker NAME --help)\n");
        for (size_t i = 0; i < workers.n; i++) {
            (void)printf("  %-11s %s\n", workers.v[i].tool.name, workers.v[i].tool.summary);
        }
        cr_workers_free(&workers);
        return argc < 3 ? 2 : 0;
    }
    const struct cr_worker *w = cr_worker_find(&workers, argv[2]);
    if (w == NULL) {
        (void)fprintf(stderr, "cutroom: no worker named %.60s (cutroom worker --help)\n", argv[2]);
        cr_workers_free(&workers);
        return 2;
    }
    bool check_only = false; /* --check asks a worker about its models: it needs no input */
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            (void)printf("(a Python worker: environment \"%s\"%s)\n", w->env, w->gpu ? ", uses the GPU" : "");
            cr_tool_help(&w->tool, stdout);
            cr_workers_free(&workers);
            return 0;
        }
        check_only = check_only || strcmp(argv[i], "--check") == 0;
    }
    struct cr_args args;
    if (!check_only && !cr_args_parse(&w->tool, argc - 3, argv + 3, &args, err)) {
        (void)fprintf(stderr, "cutroom worker %s: %s\n", w->tool.name, err);
        cr_workers_free(&workers);
        return 2;
    }
    if (!check_only && !cr_args_guard(&args, getenv("CUTROOM_OVERWRITE") != NULL, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        cr_workers_free(&workers);
        return 2;
    }
    enter_cap(&w->tool, argv);
    char python[CR_PATH];
    char script[CR_PATH];
    cr_worker_python(w->env, python);
    char **next = calloc((size_t)argc + 2, sizeof *next);
    if (next == NULL || !cr_join(script, workers.dir, w->script)) {
        free(next);
        cr_workers_free(&workers);
        return 1;
    }
    next[0] = python;
    next[1] = script;
    for (int i = 3; i < argc; i++) {
        next[i - 1] = argv[i];
    }
    execvp(python, next);
    (void)fprintf(stderr, "error: cannot run %.300s (set CUTROOM_PYTHON_%s or ~/.config/cutroom/python)\n", python,
                  strcmp(w->env, "gen") == 0 ? "GEN" : "VISION");
    free(next);
    cr_workers_free(&workers);
    return 1;
}

static int usage(FILE *to)
{
    (void)fputs("usage: cutroom                 the terminal UI, in the current directory\n"
                "       cutroom TOOL [args]     one tool (cutroom TOOL --help for its arguments)\n"
                "       cutroom worker NAME     a Python tool: models, looks, fetchers (cutroom worker --help)\n"
                "       cutroom list            every tool\n",
                to);
    return to == stdout ? 0 : 2;
}

int main(int argc, char **argv)
{
    /* --overwrite belongs to every tool: taken out here, remembered in the environment (a heavy tool
     * starts itself again under its memory ceiling, and a worker's arguments go to Python as they are) */
    {
        int kept = 0;
        for (int i = 0; i < argc; i++) {
            if (i >= 2 && strcmp(argv[i], "--overwrite") == 0) {
                (void)setenv("CUTROOM_OVERWRITE", "1", 1);
            } else {
                argv[kept++] = argv[i];
            }
        }
        argv[kept] = NULL;
        argc = kept;
    }
    if (argc < 2) {
        return cr_tui_run();
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "help") == 0) {
        (void)usage(stdout);
        return list_tools();
    }
    if (strcmp(argv[1], "list") == 0) {
        return list_tools();
    }
    if (strcmp(argv[1], "worker") == 0) {
        return run_worker(argc, argv);
    }
    const struct cr_tool *tool = cr_tool_find(argv[1]);
    if (tool == NULL) {
        (void)fprintf(stderr, "cutroom: no tool named %.60s (cutroom list)\n", argv[1]);
        return 2;
    }
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            cr_tool_help(tool, stdout);
            return 0;
        }
    }
    struct cr_args args;
    char err[CR_ERR] = "";
    if (!cr_args_parse(tool, argc - 2, argv + 2, &args, err)) {
        (void)fprintf(stderr, "cutroom %s: %s\n", tool->name, err);
        return 2;
    }
    if (!cr_args_guard(&args, getenv("CUTROOM_OVERWRITE") != NULL, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        return 2;
    }
    enter_cap(tool, argv);
    return tool->run(&args);
}
