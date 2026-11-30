#include "workers.h"

#include <jansson.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool cr_workers_dir(char out[CR_PATH])
{
    const char *env = getenv("CUTROOM_WORKERS");
    if (env != NULL && env[0] != '\0') {
        return snprintf(out, CR_PATH, "%s", env) < CR_PATH;
    }
    char self[CR_PATH];
    char dir[CR_PATH];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n <= 0) {
        return false;
    }
    self[n] = '\0';
    cr_dirname(self, dir);
    return cr_join(out, dir, "workers");
}

static enum cr_kind kind_of(const char *word)
{
    static const struct {
        const char *word;
        enum cr_kind kind;
    } map[] = {{"file-in", CR_K_FILE_IN}, {"file-out", CR_K_FILE_OUT}, {"dir", CR_K_DIR}, {"int", CR_K_INT},
               {"float", CR_K_FLOAT},     {"choice", CR_K_CHOICE},     {"flag", CR_K_FLAG}};
    for (size_t i = 0; word != NULL && i < sizeof map / sizeof map[0]; i++) {
        if (strcmp(map[i].word, word) == 0) {
            return map[i].kind;
        }
    }
    return CR_K_TEXT;
}

/* Keeps a string the tools point to until the workers are freed. */
static const char *keep(struct cr_workers *w, char *text)
{
    if (text != NULL) {
        w->texts[w->text_count++] = text;
    }
    return text;
}

static const char *default_text(struct cr_workers *w, const json_t *v)
{
    char text[64];
    if (json_is_string(v)) {
        return json_string_value(v)[0] != '\0' ? json_string_value(v) : NULL;
    }
    if (json_is_integer(v)) {
        (void)snprintf(text, sizeof text, "%lld", (long long)json_integer_value(v));
    } else if (json_is_real(v)) {
        (void)snprintf(text, sizeof text, "%g", json_real_value(v));
    } else {
        return NULL;
    }
    return keep(w, strdup(text));
}

static const char *choices_text(struct cr_workers *w, const json_t *list)
{
    size_t len = 1;
    size_t i;
    json_t *c;
    json_array_foreach(list, i, c)
    {
        len += json_is_string(c) ? strlen(json_string_value(c)) + 1 : 0;
    }
    char *text = calloc(len, 1);
    if (text == NULL || json_array_size(list) == 0) {
        free(text);
        return NULL;
    }
    json_array_foreach(list, i, c)
    {
        if (json_is_string(c)) {
            if (text[0] != '\0') {
                (void)strcat(text, "|");
            }
            (void)strcat(text, json_string_value(c));
        }
    }
    return keep(w, text);
}

bool cr_workers_load(struct cr_workers *out, char err[CR_ERR])
{
    char path[CR_PATH];
    memset(out, 0, sizeof *out);
    if (!cr_workers_dir(out->dir) || !cr_join(path, out->dir, "manifest.json")) {
        return CR_FAIL(err, "cannot tell where the workers are");
    }
    json_error_t je;
    json_t *root = json_load_file(path, 0, &je);
    if (!json_is_array(root)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: %s", path, root == NULL ? je.text : "not a list of workers");
    }
    size_t count = json_array_size(root);
    size_t param_total = 0;
    size_t i;
    json_t *jw;
    json_array_foreach(root, i, jw)
    {
        param_total += json_array_size(json_object_get(jw, "params"));
    }
    out->owner = root;
    out->v = calloc(count > 0 ? count : 1, sizeof *out->v);
    out->params = calloc(param_total > 0 ? param_total : 1, sizeof *out->params);
    out->texts = calloc(2 * param_total + 1, sizeof *out->texts);
    if (out->v == NULL || out->params == NULL || out->texts == NULL) {
        cr_workers_free(out);
        return CR_FAIL(err, "out of memory");
    }
    struct cr_param *next = out->params;
    json_array_foreach(root, i, jw)
    {
        const json_t *params = json_object_get(jw, "params");
        struct cr_worker *w = &out->v[out->n];
        const char *name = json_string_value(json_object_get(jw, "name"));
        const char *script = json_string_value(json_object_get(jw, "script"));
        size_t pn = json_array_size(params);
        /* a script name is a plain file name: nothing in the manifest can point outside the directory */
        if (name == NULL || script == NULL || strchr(script, '/') != NULL || pn > CR_MAX_PARAMS) {
            continue;
        }
        w->tool.name = name;
        w->tool.group = json_string_value(json_object_get(jw, "group"));
        w->tool.summary = json_string_value(json_object_get(jw, "summary"));
        w->tool.mem_cap = json_string_value(json_object_get(jw, "mem_cap"));
        w->tool.params = next;
        w->tool.param_count = pn;
        w->script = script;
        w->env = json_string_value(json_object_get(jw, "env"));
        w->gpu = json_is_true(json_object_get(jw, "gpu"));
        if (w->tool.group == NULL) {
            w->tool.group = "Workers";
        }
        if (w->tool.summary == NULL) {
            w->tool.summary = "";
        }
        if (w->env == NULL) {
            w->env = "none";
        }
        for (size_t k = 0; k < pn; k++) {
            const json_t *jp = json_array_get(params, k);
            const char *help = json_string_value(json_object_get(jp, "help"));
            next->name = json_string_value(json_object_get(jp, "name"));
            next->kind = kind_of(json_string_value(json_object_get(jp, "kind")));
            next->positional = json_is_true(json_object_get(jp, "positional"));
            next->required = json_is_true(json_object_get(jp, "required"));
            next->def = default_text(out, json_object_get(jp, "default"));
            next->choices = next->kind == CR_K_CHOICE ? choices_text(out, json_object_get(jp, "choices")) : NULL;
            next->help = help != NULL ? help : "";
            if (next->name == NULL || (next->kind == CR_K_CHOICE && next->choices == NULL)) {
                w->tool.name = NULL; /* a worker that cannot be described is left out */
            }
            next++;
        }
        if (w->tool.name != NULL) {
            out->n++;
        }
    }
    return true;
}

void cr_workers_free(struct cr_workers *w)
{
    for (size_t i = 0; w->texts != NULL && i < w->text_count; i++) {
        free(w->texts[i]);
    }
    free(w->texts);
    free(w->params);
    free(w->v);
    json_decref((json_t *)w->owner);
    memset(w, 0, sizeof *w);
}

const struct cr_worker *cr_worker_find(const struct cr_workers *w, const char *name)
{
    for (size_t i = 0; i < w->n; i++) {
        if (strcmp(w->v[i].tool.name, name) == 0) {
            return &w->v[i];
        }
    }
    return NULL;
}

void cr_worker_python(const char *env, char out[CR_PATH])
{
    (void)snprintf(out, CR_PATH, "python3");
    if (strcmp(env, "vision") != 0 && strcmp(env, "gen") != 0) {
        return;
    }
    const char *var = getenv(strcmp(env, "vision") == 0 ? "CUTROOM_PYTHON_VISION" : "CUTROOM_PYTHON_GEN");
    if (var != NULL && var[0] != '\0') {
        (void)snprintf(out, CR_PATH, "%s", var);
        return;
    }
    char path[CR_PATH];
    char err[CR_ERR];
    cr_expand("~/.config/cutroom/python", path);
    char *text = cr_read_file(path, NULL, err);
    size_t len = strlen(env);
    for (char *line = text; line != NULL && *line != '\0';) {
        char *end = strchr(line, '\n');
        if (end != NULL) {
            *end = '\0';
        }
        while (*line == ' ' || *line == '\t') {
            line++;
        }
        if (strncmp(line, env, len) == 0) {
            const char *p = line + len;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            if (*p == '=') {
                p++;
                while (*p == ' ' || *p == '\t') {
                    p++;
                }
                char value[CR_PATH];
                (void)snprintf(value, sizeof value, "%s", p);
                size_t n = strlen(value);
                while (n > 0 && (value[n - 1] == ' ' || value[n - 1] == '\t' || value[n - 1] == '\r')) {
                    value[--n] = '\0';
                }
                if (n > 0) {
                    cr_expand(value, out);
                }
            }
        }
        line = end != NULL ? end + 1 : NULL;
    }
    free(text);
}
