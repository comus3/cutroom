#include "tools.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int param_index(const struct cr_tool *tool, const char *name)
{
    for (size_t i = 0; i < tool->param_count; i++) {
        if (strcmp(tool->params[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int must_index(const struct cr_args *args, const char *name)
{
    int i = param_index(args->tool, name);
    if (i < 0) {
        (void)fprintf(stderr, "cutroom: tool %s has no parameter %s\n", args->tool->name, name);
        abort();
    }
    return i;
}

static bool is_number(const char *text, bool integer)
{
    char *end = NULL;
    errno = 0;
    if (integer) {
        (void)strtol(text, &end, 10);
    } else {
        (void)strtod(text, &end);
    }
    return errno == 0 && end != text && *end == '\0';
}

static bool in_choices(const char *choices, const char *value)
{
    size_t len = strlen(value);
    for (const char *p = choices; p != NULL && *p != '\0';) {
        const char *bar = strchr(p, '|');
        size_t n = bar != NULL ? (size_t)(bar - p) : strlen(p);
        if (n == len && strncmp(p, value, n) == 0) {
            return true;
        }
        p = bar != NULL ? bar + 1 : NULL;
    }
    return false;
}

bool cr_param_check(const struct cr_param *p, const char *value, char err[CR_ERR])
{
    switch (p->kind) {
    case CR_K_INT:
        return is_number(value, true) || CR_FAIL(err, "%s: '%.80s' is not a whole number", p->name, value);
    case CR_K_FLOAT:
        return is_number(value, false) || CR_FAIL(err, "%s: '%.80s' is not a number", p->name, value);
    case CR_K_CHOICE:
        return in_choices(p->choices, value) ||
               CR_FAIL(err, "%s: '%.80s' is not one of %s", p->name, value, p->choices);
    case CR_K_FILE_IN:
        return cr_exists(value) || CR_FAIL(err, "%s: %.300s does not exist", p->name, value);
    case CR_K_FILE_OUT:
    case CR_K_DIR:
    case CR_K_TEXT:
    case CR_K_FLAG:
        break;
    }
    return true;
}

bool cr_args_parse(const struct cr_tool *tool, int argc, char **argv, struct cr_args *args, char err[CR_ERR])
{
    memset(args, 0, sizeof *args);
    args->tool = tool;
    if (tool->param_count > CR_MAX_PARAMS) {
        return CR_FAIL(err, "tool %s has too many parameters", tool->name);
    }
    size_t next_positional = 0;
    bool only_positionals = false;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!only_positionals && strcmp(a, "--") == 0) {
            only_positionals = true;
            continue;
        }
        if (!only_positionals && strncmp(a, "--", 2) == 0) {
            int k = param_index(tool, a + 2);
            if (k < 0 || tool->params[k].positional) {
                return CR_FAIL(err, "unknown option %.80s (see: cutroom %s --help)", a, tool->name);
            }
            if (tool->params[k].kind == CR_K_FLAG) {
                args->value[k] = "1";
            } else if (i + 1 >= argc) {
                return CR_FAIL(err, "%.80s needs a value", a);
            } else {
                args->value[k] = argv[++i];
            }
            args->given[k] = true;
            continue;
        }
        while (next_positional < tool->param_count && !tool->params[next_positional].positional) {
            next_positional++;
        }
        if (next_positional >= tool->param_count) {
            return CR_FAIL(err, "unexpected argument '%.80s' (see: cutroom %s --help)", a, tool->name);
        }
        args->value[next_positional] = a;
        args->given[next_positional] = true;
        next_positional++;
    }
    for (size_t k = 0; k < tool->param_count; k++) {
        const struct cr_param *p = &tool->params[k];
        if (!args->given[k]) {
            if (p->required) {
                return CR_FAIL(err, "%s%s is required (see: cutroom %s --help)", p->positional ? "" : "--", p->name,
                               tool->name);
            }
            args->value[k] = p->kind == CR_K_FLAG ? NULL : p->def;
        }
        if (args->value[k] != NULL && p->kind != CR_K_FLAG && !cr_param_check(p, args->value[k], err)) {
            return false;
        }
    }
    return true;
}

bool cr_args_guard(const struct cr_args *args, bool overwrite, char err[CR_ERR])
{
    const struct cr_tool *tool = args->tool;
    for (size_t k = 0; k < tool->param_count; k++) {
        char out[CR_PATH];
        struct stat so;
        if (tool->params[k].kind != CR_K_FILE_OUT || !args->given[k] || args->value[k] == NULL) {
            continue;
        }
        cr_expand(args->value[k], out);
        if (stat(out, &so) != 0 || !S_ISREG(so.st_mode)) {
            continue;
        }
        for (size_t j = 0; j < tool->param_count; j++) {
            char in[CR_PATH];
            struct stat si;
            if (tool->params[j].kind != CR_K_FILE_IN || args->value[j] == NULL) {
                continue;
            }
            cr_expand(args->value[j], in);
            if (stat(in, &si) == 0 && si.st_dev == so.st_dev && si.st_ino == so.st_ino) {
                return CR_FAIL(err, "%.300s is also this tool's input: give the result another name", out);
            }
        }
        if (!overwrite) {
            return CR_FAIL(err, "%.300s already exists: give the result another name, or add --overwrite", out);
        }
    }
    return true;
}

const char *cr_arg(const struct cr_args *args, const char *name)
{
    return args->value[must_index(args, name)];
}

double cr_arg_num(const struct cr_args *args, const char *name)
{
    const char *v = cr_arg(args, name);
    return v != NULL ? strtod(v, NULL) : 0.0;
}

long cr_arg_int(const struct cr_args *args, const char *name)
{
    const char *v = cr_arg(args, name);
    return v != NULL ? strtol(v, NULL, 10) : 0;
}

bool cr_arg_flag(const struct cr_args *args, const char *name)
{
    return cr_arg(args, name) != NULL;
}

bool cr_arg_given(const struct cr_args *args, const char *name)
{
    return args->given[must_index(args, name)];
}

static const char *kind_word(enum cr_kind k)
{
    switch (k) {
    case CR_K_FILE_IN:
    case CR_K_FILE_OUT:
        return "FILE";
    case CR_K_DIR:
        return "DIR";
    case CR_K_INT:
        return "N";
    case CR_K_FLOAT:
        return "X";
    case CR_K_TEXT:
        return "TEXT";
    case CR_K_CHOICE:
        return "CHOICE";
    case CR_K_FLAG:
        break;
    }
    return "";
}

void cr_tool_help(const struct cr_tool *tool, FILE *to)
{
    (void)fprintf(to, "cutroom %s", tool->name);
    for (size_t i = 0; i < tool->param_count; i++) {
        const struct cr_param *p = &tool->params[i];
        if (p->positional) {
            (void)fprintf(to, p->required ? " %s" : " [%s]", p->name);
        }
    }
    (void)fprintf(to, " [options]\n  %s\n", tool->summary);
    if (tool->details != NULL) {
        (void)fprintf(to, "\n%s\n", tool->details);
    }
    (void)fprintf(to, "\n");
    for (size_t i = 0; i < tool->param_count; i++) {
        const struct cr_param *p = &tool->params[i];
        char left[64];
        if (p->positional) {
            (void)snprintf(left, sizeof left, "%s", p->name);
        } else if (p->kind == CR_K_FLAG) {
            (void)snprintf(left, sizeof left, "--%s", p->name);
        } else if (p->kind == CR_K_CHOICE) {
            (void)snprintf(left, sizeof left, "--%s %.40s", p->name, p->choices);
        } else {
            (void)snprintf(left, sizeof left, "--%s %s", p->name, kind_word(p->kind));
        }
        (void)fprintf(to, "  %-26s %s", left, p->help);
        if (p->def != NULL && p->kind != CR_K_FLAG) {
            (void)fprintf(to, " (default: %s)", p->def);
        }
        (void)fprintf(to, "\n");
    }
    if (tool->mem_cap != NULL) {
        (void)fprintf(to, "\nRuns under a memory ceiling of %s (CUTROOM_MEM_CAP overrides, CUTROOM_NO_CAP=1 removes).\n",
                      tool->mem_cap);
    }
}

const struct cr_tool *cr_tool_find(const char *name)
{
    for (size_t i = 0; i < cr_tool_count; i++) {
        if (strcmp(cr_tools[i]->name, name) == 0) {
            return cr_tools[i];
        }
    }
    return NULL;
}
