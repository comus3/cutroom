#include "project.h"

#include <jansson.h>
#include <stdlib.h>
#include <string.h>

bool cr_clips_add(struct cr_clips *clips, const struct cr_clip *clip)
{
    /* grown by a fresh block and a copy: lists are short and this stays simple to reason about */
    struct cr_clip *bigger = calloc(clips->n + 1, sizeof *bigger);
    if (bigger == NULL) {
        return false;
    }
    if (clips->n > 0) {
        memcpy(bigger, clips->v, clips->n * sizeof *bigger);
    }
    bigger[clips->n] = *clip;
    free(clips->v);
    clips->v = bigger;
    clips->n++;
    return true;
}

bool cr_clips_load(const char *json_path, struct cr_clips *out, char err[CR_ERR])
{
    out->v = NULL;
    out->n = 0;
    if (!cr_exists(json_path)) {
        return true;
    }
    json_error_t je;
    json_t *root = json_load_file(json_path, 0, &je);
    if (!json_is_array(root)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: %s", json_path, root == NULL ? je.text : "not a list of clips");
    }
    size_t i;
    json_t *c;
    bool ok = true;
    json_array_foreach(root, i, c)
    {
        const char *path = json_string_value(json_object_get(c, "path"));
        struct cr_clip clip;
        memset(&clip, 0, sizeof clip);
        if (path == NULL) {
            continue;
        }
        (void)snprintf(clip.path, sizeof clip.path, "%s", path);
        clip.size = json_integer_value(json_object_get(c, "size"));
        clip.duration = json_number_value(json_object_get(c, "duration"));
        ok = ok && cr_clips_add(out, &clip);
    }
    json_decref(root);
    if (!ok) {
        cr_clips_free(out);
        return CR_FAIL(err, "out of memory");
    }
    return true;
}

bool cr_clips_save(const char *json_path, const struct cr_clips *clips, char err[CR_ERR])
{
    json_t *root = json_array();
    for (size_t i = 0; root != NULL && i < clips->n; i++) {
        (void)json_array_append_new(root, json_pack("{s:s, s:I, s:f}", "path", clips->v[i].path, "size",
                                                    (json_int_t)clips->v[i].size, "duration",
                                                    clips->v[i].duration));
    }
    char *text = root != NULL ? json_dumps(root, JSON_INDENT(1)) : NULL;
    json_decref(root);
    if (text == NULL) {
        return CR_FAIL(err, "out of memory");
    }
    bool ok = cr_write_file(json_path, text, strlen(text), err);
    free(text);
    return ok;
}

const struct cr_clip *cr_clips_find(const struct cr_clips *clips, const char *path)
{
    for (size_t i = 0; i < clips->n; i++) {
        if (strcmp(clips->v[i].path, path) == 0) {
            return &clips->v[i];
        }
    }
    return NULL;
}

void cr_clips_free(struct cr_clips *clips)
{
    free(clips->v);
    clips->v = NULL;
    clips->n = 0;
}

bool cr_refs_open(const char *refs_json, const char *cache_dir, struct cr_refs *out, char err[CR_ERR])
{
    out->v = NULL;
    out->n = 0;
    if (refs_json == NULL || !cr_exists(refs_json)) {
        return true;
    }
    json_error_t je;
    json_t *root = json_load_file(refs_json, 0, &je);
    if (!json_is_array(root)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: %s", refs_json, root == NULL ? je.text : "not a list of song paths");
    }
    if (!cr_mkdirs(cache_dir)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: cannot create the cache directory", cache_dir);
    }
    size_t count = json_array_size(root);
    out->v = calloc(count > 0 ? count : 1, sizeof *out->v);
    bool ok = out->v != NULL;
    for (size_t i = 0; ok && i < count; i++) {
        const char *p = json_string_value(json_array_get(root, i));
        char path[CR_PATH];
        if (p == NULL) {
            ok = CR_FAIL(err, "%.300s: entry %zu is not a path", refs_json, i + 1);
            break;
        }
        cr_expand(p, path);
        out->v[out->n] = cr_ref_open(path, cache_dir, err);
        ok = out->v[out->n] != NULL;
        out->n += ok ? 1U : 0U;
    }
    json_decref(root);
    if (!ok) {
        cr_refs_close(out);
    }
    return ok;
}

void cr_refs_close(struct cr_refs *refs)
{
    for (size_t i = 0; refs->v != NULL && i < refs->n; i++) {
        cr_ref_close(refs->v[i]);
    }
    free(refs->v);
    refs->v = NULL;
    refs->n = 0;
}
