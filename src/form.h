/* form: a tool's parameters as editable text fields, and the command they make. Pure. */
#ifndef CR_FORM_H
#define CR_FORM_H

#include <stdbool.h>
#include <stddef.h>

#include "proc.h"
#include "tools.h"

#define CR_FIELD 1024

struct cr_form {
    const struct cr_tool *tool;
    bool worker; /* started as "cutroom worker NAME" */
    char value[CR_MAX_PARAMS][CR_FIELD]; /* "" = not set; flags: "1" or "" */
};

/* Every field at its default. */
void cr_form_init(struct cr_form *form, const struct cr_tool *tool, bool worker);
/* Checks the fields (required ones filled, numbers are numbers, input files exist) and builds
 * the command: self, ["worker"], the tool's name, positionals, then --name value for what
 * differs from the defaults. false with the reason and the field at fault. */
bool cr_form_command(const struct cr_form *form, const char *self, struct cr_argv *out, size_t *bad_field,
                     char err[CR_ERR]);
/* Space on a flag, left/right on a choice (step = -1 or +1). true when the value changed. */
bool cr_form_cycle(struct cr_form *form, size_t field, int step);

#endif
