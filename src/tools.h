/* tools: what a tool is. One description serves the command line (arguments, --help) and the
 * terminal UI (the form it shows), so the two cannot drift apart.
 *
 *   cutroom TOOL [positional ...] [--name value ...] [--flag ...]
 */
#ifndef CR_TOOLS_H
#define CR_TOOLS_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

enum cr_kind {
    CR_K_FILE_IN,  /* a file that must exist */
    CR_K_FILE_OUT, /* a file to write */
    CR_K_DIR,      /* a directory */
    CR_K_INT,
    CR_K_FLOAT,
    CR_K_TEXT,
    CR_K_CHOICE,   /* one of `choices` ("a|b|c") */
    CR_K_FLAG,     /* present or not */
};

struct cr_param {
    const char *name;    /* "seed", "p-sync": --seed, --p-sync; positionals are named for --help */
    enum cr_kind kind;
    bool positional;
    bool required;
    const char *def;     /* default as text, NULL = none */
    const char *choices; /* CR_K_CHOICE: "a|b|c" */
    const char *help;
};

#define CR_MAX_PARAMS 32

struct cr_tool;

/* The values a tool was called with. */
struct cr_args {
    const struct cr_tool *tool;
    const char *value[CR_MAX_PARAMS]; /* by parameter: given, else the default, else NULL */
    bool given[CR_MAX_PARAMS];
};

struct cr_tool {
    const char *name;
    const char *group;   /* "Music", "Footage", "Edit", "Effects", "Output", "Models" */
    const char *summary; /* one line */
    const char *details; /* a paragraph for --help and the UI, may be NULL */
    const struct cr_param *params;
    size_t param_count;
    const char *mem_cap; /* a heavy tool runs under this memory ceiling ("8G"); NULL = light */
    int (*run)(const struct cr_args *args); /* the exit status */
};

/* Fills args from a command line (argv after the tool's name). false with a reason. */
bool cr_args_parse(const struct cr_tool *tool, int argc, char **argv, struct cr_args *args, char err[CR_ERR]);
/* Protects files that are already there: an output named on the command line that exists is refused
 * unless overwrite is set, and an output that is one of the tool's own inputs is always refused.
 * (Outputs left at their default are the project's working files and are rewritten freely.) */
bool cr_args_guard(const struct cr_args *args, bool overwrite, char err[CR_ERR]);
/* Checks one value against its parameter's kind (numbers are numbers, choices are listed). */
bool cr_param_check(const struct cr_param *p, const char *value, char err[CR_ERR]);

/* Lookups. A parameter the tool does not have is a programming error: these abort. */
const char *cr_arg(const struct cr_args *args, const char *name); /* NULL = not given, no default */
double cr_arg_num(const struct cr_args *args, const char *name);  /* 0 when not given */
long cr_arg_int(const struct cr_args *args, const char *name);
bool cr_arg_flag(const struct cr_args *args, const char *name);
bool cr_arg_given(const struct cr_args *args, const char *name);

void cr_tool_help(const struct cr_tool *tool, FILE *to);

/* Every built-in tool, in the order the UI lists them. */
extern const struct cr_tool *const cr_tools[];
extern const size_t cr_tool_count;
const struct cr_tool *cr_tool_find(const char *name);

#endif
