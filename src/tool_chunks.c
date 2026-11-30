/* cutroom chunks: run any renderer in parallel chunks with a cache, then join the pieces. */
#include <jansson.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fxutil.h"
#include "tools.h"

struct chunk {
    double from;
    double to;
    char key[96];
    char fin[CR_PATH];  /* <cache>/<key>.mp4 */
    char part[CR_PATH]; /* what the renderer writes, renamed to fin when it succeeded */
    char log[CR_PATH];  /* its standard error */
    bool cached;
    bool ok;
};

struct state {
    struct chunk *c;
    size_t *todo; /* chunk index of each command */
    size_t count;
    size_t finished;
};

static bool key_ok(const char *k)
{
    if (k[0] == '\0' || k[0] == '.') {
        return false;
    }
    for (; *k != '\0'; k++) {
        if (!((*k >= 'a' && *k <= 'z') || (*k >= 'A' && *k <= 'Z') || (*k >= '0' && *k <= '9') || *k == '-' ||
              *k == '_' || *k == '.')) {
            return false;
        }
    }
    return true;
}

static void on_done(void *ctx, size_t i, bool ok)
{
    struct state *s = ctx;
    struct chunk *c = &s->c[s->todo[i]];
    c->ok = ok && cr_file_size(c->part) > 0 && rename(c->part, c->fin) == 0;
    if (!c->ok) {
        (void)unlink(c->part);
    }
    s->finished++;
    cr_progress(s->finished, s->count);
}

/* token with {from} {to} {out} {index} replaced */
static bool fill(const char *tok, const struct chunk *c, size_t index, char out[CR_PATH])
{
    size_t n = 0;
    for (const char *p = tok; *p != '\0';) {
        char val[CR_PATH];
        const char *name = NULL;
        size_t nl = 0;
        if (*p == '{') {
            static const char *const names[] = {"{from}", "{to}", "{out}", "{index}"};
            for (size_t k = 0; k < 4; k++) {
                if (strncmp(p, names[k], strlen(names[k])) == 0) {
                    name = names[k];
                    nl = strlen(names[k]);
                    if (k == 0) {
                        (void)snprintf(val, sizeof val, "%.5f", c->from);
                    } else if (k == 1) {
                        (void)snprintf(val, sizeof val, "%.5f", c->to);
                    } else if (k == 2) {
                        (void)snprintf(val, sizeof val, "%s", c->part);
                    } else {
                        (void)snprintf(val, sizeof val, "%zu", index);
                    }
                    break;
                }
            }
        }
        if (name != NULL) {
            size_t vl = strlen(val);
            if (n + vl >= CR_PATH) {
                return false;
            }
            memcpy(out + n, val, vl);
            n += vl;
            p += nl;
        } else {
            if (n + 1 >= CR_PATH) {
                return false;
            }
            out[n++] = *p++;
        }
    }
    out[n] = '\0';
    return true;
}

static bool parse_jobs(const char *path, struct chunk **out, size_t *count, char err[CR_ERR])
{
    json_error_t je;
    json_t *root = json_load_file(path, 0, &je);
    if (!json_is_array(root) || json_array_size(root) == 0) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: expected a non-empty JSON list of {from, to, key}", path);
    }
    size_t n = json_array_size(root);
    struct chunk *c = calloc(n, sizeof *c);
    if (c == NULL) {
        json_decref(root);
        return CR_FAIL(err, "out of memory");
    }
    for (size_t i = 0; i < n; i++) {
        json_t *e = json_array_get(root, i);
        json_t *f = json_object_get(e, "from");
        json_t *t = json_object_get(e, "to");
        const char *key = json_string_value(json_object_get(e, "key"));
        if (!json_is_number(f) || !json_is_number(t) || json_number_value(t) <= json_number_value(f)) {
            free(c);
            json_decref(root);
            return CR_FAIL(err, "%.300s: job %zu needs numbers from < to", path, i + 1);
        }
        c[i].from = json_number_value(f);
        c[i].to = json_number_value(t);
        if (key == NULL) {
            char text[64];
            (void)snprintf(text, sizeof text, "%.5f-%.5f", c[i].from, c[i].to);
            (void)snprintf(c[i].key, sizeof c[i].key, "chunk-%016llx", (unsigned long long)cr_hash_str(text, CR_HASH_START));
        } else if (!key_ok(key) || strlen(key) >= sizeof c[i].key) {
            free(c);
            json_decref(root);
            return CR_FAIL(err, "%.300s: job %zu: a key is letters, digits, - _ . (up to 95)", path, i + 1);
        } else {
            (void)snprintf(c[i].key, sizeof c[i].key, "%s", key);
        }
    }
    json_decref(root);
    *out = c;
    *count = n;
    return true;
}

static void quote_to(FILE *f, const char *path)
{
    (void)fputs("file '", f);
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '\'') {
            (void)fputs("'\\''", f);
        } else {
            (void)fputc(*p, f);
        }
    }
    (void)fputs("'\n", f);
}

static int run(const struct cr_args *args)
{
    char err[CR_ERR] = "";
    char jobs_path[CR_PATH];
    char out[CR_PATH];
    char part[CR_PATH];
    char scratch[CR_PATH];
    char cache[CR_PATH];
    char list[CR_PATH];
    char audio[CR_PATH];
    struct chunk *chunks = NULL;
    size_t n = 0;
    cr_expand(cr_arg(args, "jobs_file"), jobs_path);
    cr_expand(cr_arg(args, "out"), out);
    long parallel = cr_arg_int(args, "jobs");
    if (parallel < 1) {
        return fx_error("jobs must be at least 1");
    }
    if (!parse_jobs(jobs_path, &chunks, &n, err)) {
        return fx_error("%s", err);
    }
    struct cr_argv base;
    cr_argv_init(&base);
    if (!fx_split_cmd(cr_arg(args, "cmd"), &base, err)) {
        cr_argv_free(&base);
        free(chunks);
        return fx_error("%s", err);
    }
    if (!fx_part_name(out, part) || snprintf(scratch, sizeof scratch, "%s.chunks.XXXXXX", out) >= (int)sizeof scratch ||
        mkdtemp(scratch) == NULL) {
        cr_argv_free(&base);
        free(chunks);
        return fx_error("cannot make a scratch directory next to %.300s", out);
    }
    bool own_cache = !cr_arg_given(args, "cache");
    if (own_cache) {
        (void)snprintf(cache, sizeof cache, "%s", scratch);
    } else {
        cr_expand(cr_arg(args, "cache"), cache);
        if (!cr_mkdirs(cache)) {
            cr_argv_free(&base);
            free(chunks);
            (void)rmdir(scratch);
            return fx_error("cannot create %.300s", cache);
        }
    }
    int status = 0;
    struct cr_argv *cmds = calloc(n, sizeof *cmds);
    const char **logs = calloc(n, sizeof *logs);
    size_t *todo = calloc(n, sizeof *todo);
    if (cmds == NULL || logs == NULL || todo == NULL) {
        status = fx_error("out of memory");
        goto cleanup;
    }
    size_t reused = 0;
    size_t run_count = 0;
    for (size_t i = 0; i < n; i++) {
        struct chunk *c = &chunks[i];
        char name[200];
        (void)snprintf(name, sizeof name, "%.100s.mp4", c->key);
        bool fits = cr_join(c->fin, cache, name);
        (void)snprintf(name, sizeof name, "%.100s.part.mp4", c->key);
        fits = fits && cr_join(c->part, cache, name);
        (void)snprintf(name, sizeof name, "%.100s.stderr.log", c->key);
        fits = fits && cr_join(c->log, cache, name);
        if (!fits) {
            status = fx_error("cache path too long");
            goto cleanup;
        }
        if (cr_file_size(c->fin) > 0) {
            c->cached = true;
            c->ok = true;
            reused++;
            continue;
        }
        struct cr_argv *a = &cmds[run_count];
        cr_argv_init(a);
        cr_argv_adds(a, "nice", "-n", "10", (char *)NULL);
        for (size_t k = 0; k < base.n; k++) {
            char tok[CR_PATH];
            if (!fill(base.v[k], c, i, tok)) {
                status = fx_error("an argument of --cmd is too long");
                goto cleanup;
            }
            cr_argv_add(a, tok);
        }
        logs[run_count] = c->log;
        todo[run_count] = i;
        run_count++;
    }
    (void)printf("cache: %zu of %zu chunks reused, %zu to render\n", reused, n, run_count);
    if (run_count > 0) {
        struct state st = {chunks, todo, run_count, 0};
        (void)fx_pool(cmds, logs, run_count, (size_t)parallel, on_done, &st);
        cr_progress_end();
    }
    size_t failed = 0;
    for (size_t i = 0; i < n; i++) {
        if (!chunks[i].ok) {
            char *tail = fx_tail_of(chunks[i].log, 600);
            (void)fprintf(stderr, "chunk %zu (%.3f s to %.3f s) failed:\n%s\n", i, chunks[i].from, chunks[i].to,
                          tail != NULL ? tail : "");
            free(tail);
            failed++;
        }
    }
    if (failed > 0) {
        status = fx_error("%zu of %zu chunks failed; %.300s was not written", failed, n, out);
        goto cleanup;
    }
    /* join with the concat demuxer, stream copy, and the sound on top */
    if (!cr_join(list, scratch, "list.txt")) {
        status = fx_error("path too long");
        goto cleanup;
    }
    FILE *lf = fopen(list, "w");
    if (lf == NULL) {
        status = fx_error("cannot write %.300s", list);
        goto cleanup;
    }
    for (size_t i = 0; i < n; i++) {
        char full[CR_PATH];
        if (cr_absolute(chunks[i].fin, full)) {
            quote_to(lf, full);
        }
    }
    if (fclose(lf) != 0) {
        status = fx_error("cannot write %.300s", list);
        goto cleanup;
    }
    struct cr_argv j;
    cr_argv_init(&j);
    fx_ffmpeg_argv(&j);
    cr_argv_adds(&j, "-y", "-f", "concat", "-safe", "0", "-i", list, (char *)NULL);
    if (cr_arg_given(args, "audio")) {
        cr_expand(cr_arg(args, "audio"), audio);
        cr_argv_add(&j, "-ss");
        cr_argv_addf(&j, "%.5f", cr_arg_num(args, "audio-from"));
        cr_argv_adds(&j, "-i", audio, "-map", "0:v", "-map", "1:a", "-c:v", "copy", "-c:a", "aac", "-b:a", "192k",
                     "-shortest", part, (char *)NULL);
    } else {
        cr_argv_adds(&j, "-map", "0", "-c", "copy", part, (char *)NULL);
    }
    (void)fflush(stdout);
    bool ok = cr_run(&j, NULL, NULL, false, err);
    cr_argv_free(&j);
    if (!ok || rename(part, out) != 0) {
        status = fx_error("joining the chunks failed (%s)", err);
        (void)unlink(part);
        goto cleanup;
    }
    (void)printf("joined %zu chunks\n", n);
    (void)printf("done %s\n", out);
cleanup:
    if (cmds != NULL) {
        for (size_t i = 0; i < n; i++) {
            cr_argv_free(&cmds[i]);
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (status == 0 || !chunks[i].cached) {
            (void)unlink(chunks[i].log);
        }
        (void)unlink(chunks[i].part);
        if (own_cache) {
            (void)unlink(chunks[i].fin);
        }
    }
    (void)cr_join(list, scratch, "list.txt");
    (void)unlink(list);
    (void)rmdir(scratch);
    free(cmds);
    free(logs);
    free(todo);
    cr_argv_free(&base);
    free(chunks);
    return status;
}

static const struct cr_param params[] = {
    {"jobs_file", CR_K_FILE_IN, true, true, NULL, NULL, "JSON list of {from, to, key} in film order"},
    {"out", CR_K_FILE_OUT, true, true, NULL, NULL, "the joined film (.mp4)"},
    {"cmd", CR_K_TEXT, false, true, NULL, NULL,
     "the renderer for one chunk; {from} {to} {out} {index} are replaced (split on spaces, quotes group, no shell)"},
    {"jobs", CR_K_INT, false, false, "3", NULL, "chunks rendered at the same time"},
    {"cache", CR_K_DIR, false, false, NULL, NULL, "folder of finished chunks, <key>.mp4; reused when the key matches"},
    {"audio", CR_K_FILE_IN, false, false, NULL, NULL, "sound to put under the joined film"},
    {"audio-from", CR_K_FLOAT, false, false, "0", NULL, "where in the sound file to start, seconds"},
};

const struct cr_tool cr_tool_chunks = {
    .name = "chunks",
    .group = "Output",
    .summary = "Render a film in parallel chunks with a cache, then join them",
    .details = "For any renderer that can make a time range of the film. The caller computes a key for each chunk\n"
               "(a fingerprint of everything the chunk depends on): a chunk whose <cache>/<key>.mp4 exists is\n"
               "reused, the others are rendered with --cmd, at most --jobs at a time, and stored in the cache.\n"
               "Then all chunks are joined by stream copy, with the sound added when --audio is given. One failed\n"
               "chunk stops the join: its range and the tail of its error output are reported and OUT is not\n"
               "written. The renderer must write {out} (an .mp4).",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = "8G",
    .run = run,
};
