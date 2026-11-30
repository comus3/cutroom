#include "form.h"

#include <string.h>

void cr_form_init(struct cr_form *form, const struct cr_tool *tool, bool worker)
{
    memset(form, 0, sizeof *form);
    form->tool = tool;
    form->worker = worker;
    for (size_t i = 0; i < tool->param_count && i < CR_MAX_PARAMS; i++) {
        const struct cr_param *p = &tool->params[i];
        if (p->def != NULL && p->kind != CR_K_FLAG) {
            (void)snprintf(form->value[i], CR_FIELD, "%s", p->def);
        }
    }
}

bool cr_form_command(const struct cr_form *form, const char *self, struct cr_argv *out, size_t *bad_field,
                     char err[CR_ERR])
{
    const struct cr_tool *tool = form->tool;
    cr_argv_init(out);
    cr_argv_add(out, self);
    if (form->worker) {
        cr_argv_add(out, "worker");
    }
    cr_argv_add(out, tool->name);
    bool gap = false; /* an optional positional left empty: none may follow it */
    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0; i < tool->param_count; i++) {
            const struct cr_param *p = &tool->params[i];
            const char *v = form->value[i];
            if (p->positional != (pass == 0)) {
                continue;
            }
            *bad_field = i;
            if (v[0] == '\0') {
                if (p->required) {
                    cr_argv_free(out);
                    return CR_FAIL(err, "%s is required", p->name);
                }
                gap = gap || p->positional;
                continue;
            }
            if (p->kind != CR_K_FLAG && !cr_param_check(p, v, err)) {
                cr_argv_free(out);
                return false;
            }
            if (p->positional) {
                if (gap) {
                    cr_argv_free(out);
                    return CR_FAIL(err, "%s is set but an argument before it is empty", p->name);
                }
                if (pass == 0 && strncmp(v, "--", 2) == 0) {
                    cr_argv_add(out, "--"); /* a value that looks like an option */
                    gap = false;
                }
                cr_argv_add(out, v);
            } else if (p->kind == CR_K_FLAG) {
                cr_argv_addf(out, "--%s", p->name);
            } else if (p->def == NULL || strcmp(p->def, v) != 0) {
                cr_argv_addf(out, "--%s", p->name);
                cr_argv_add(out, v);
            }
        }
    }
    if (out->failed) {
        cr_argv_free(out);
        return CR_FAIL(err, "out of memory");
    }
    return true;
}

bool cr_form_cycle(struct cr_form *form, size_t field, int step)
{
    const struct cr_param *p = &form->tool->params[field];
    char *v = form->value[field];
    if (p->kind == CR_K_FLAG) {
        (void)snprintf(v, CR_FIELD, "%s", v[0] == '\0' ? "1" : "");
        return true;
    }
    if (p->kind != CR_K_CHOICE || p->choices == NULL) {
        return false;
    }
    /* the choices as pieces of "a|b|c" */
    const char *start[32];
    size_t len[32];
    size_t count = 0;
    size_t current = 0;
    for (const char *c = p->choices; count < 32;) {
        const char *bar = strchr(c, '|');
        start[count] = c;
        len[count] = bar != NULL ? (size_t)(bar - c) : strlen(c);
        if (strlen(v) == len[count] && strncmp(v, c, len[count]) == 0) {
            current = count;
        }
        count++;
        if (bar == NULL) {
            break;
        }
        c = bar + 1;
    }
    size_t next = (current + count + (step < 0 ? count - 1 : 1)) % count;
    (void)snprintf(v, CR_FIELD, "%.*s", (int)len[next], start[next]);
    return true;
}
