/* Small things: random source, hashes, paths, tool arguments, forms, job lines, workers. */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "form.h"
#include "jobs.h"
#include "tools.h"
#include "util.h"
#include "workers.h"

static int ran;
static int fake_run(const struct cr_args *args)
{
    (void)args;
    ran++;
    return 0;
}

static const struct cr_param params[] = {
    {"in", CR_K_FILE_IN, true, true, NULL, NULL, "input"},
    {"out", CR_K_FILE_OUT, true, false, NULL, NULL, "output"},
    {"seed", CR_K_INT, false, false, "7", NULL, "seed"},
    {"gain", CR_K_FLOAT, false, false, "1.5", NULL, "gain"},
    {"mode", CR_K_CHOICE, false, false, "a", "a|bb|c", "mode"},
    {"fast", CR_K_FLAG, false, false, NULL, NULL, "fast"},
    {"note", CR_K_TEXT, false, false, NULL, NULL, "note"},
};
static const struct cr_tool tool = {"demo", "Group", "A demo", NULL, params, 7, NULL, fake_run};

static bool parse(int argc, const char *const *argv, struct cr_args *args, char err[CR_ERR])
{
    char *copy[16];
    for (int i = 0; i < argc; i++) {
        copy[i] = strdup(argv[i]);
    }
    /* the values point into copy: the test's strings are literals, so read them from there */
    bool ok = cr_args_parse(&tool, argc, copy, args, err);
    for (int i = 0; i < argc; i++) {
        for (size_t k = 0; ok && k < tool.param_count; k++) {
            if (args->value[k] == copy[i]) {
                args->value[k] = argv[i];
            }
        }
        free(copy[i]);
    }
    return ok;
}

static void test_guard(void)
{
    struct cr_args a;
    char err[CR_ERR] = "";
    char here[] = "/tmp/cutroom-guard.XXXXXX";
    int fd = mkstemp(here);
    CHECK(fd >= 0);
    if (fd >= 0) {
        (void)close(fd);
    }
    /* a result that is not there yet: fine */
    const char *fresh[] = {"/dev/null", "/tmp/cutroom-guard-not-there.mp4"};
    CHECK(parse(2, fresh, &a, err) && cr_args_guard(&a, false, err));
    /* a result that exists: refused, unless overwriting was asked for */
    const char *taken[] = {"/dev/null", here};
    CHECK(parse(2, taken, &a, err));
    CHECK(!cr_args_guard(&a, false, err) && strstr(err, "already exists") != NULL);
    CHECK(cr_args_guard(&a, true, err));
    /* a result that is the tool's own input: refused whatever was asked */
    const char *same[] = {here, here};
    CHECK(parse(2, same, &a, err));
    CHECK(!cr_args_guard(&a, false, err) && strstr(err, "input") != NULL);
    CHECK(!cr_args_guard(&a, true, err));
    /* no result named: nothing to protect */
    const char *none[] = {here};
    CHECK(parse(1, none, &a, err) && cr_args_guard(&a, false, err));
    (void)unlink(here);
}

static void test_args(void)
{
    struct cr_args a;
    char err[CR_ERR] = "";
    const char *ok1[] = {"/dev/null", "o.mp4", "--seed", "42", "--fast", "--mode", "bb"};
    CHECK(parse(7, ok1, &a, err));
    CHECK(strcmp(cr_arg(&a, "in"), "/dev/null") == 0 && strcmp(cr_arg(&a, "out"), "o.mp4") == 0);
    CHECK(cr_arg_int(&a, "seed") == 42 && cr_arg_flag(&a, "fast") && strcmp(cr_arg(&a, "mode"), "bb") == 0);
    CHECK(fabs(cr_arg_num(&a, "gain") - 1.5) < 1e-12 && !cr_arg_given(&a, "gain") && cr_arg_given(&a, "seed"));
    CHECK(cr_arg(&a, "note") == NULL);
    const char *ok2[] = {"--seed", "1", "/dev/null"};
    CHECK(parse(3, ok2, &a, err) && cr_arg(&a, "out") == NULL && !cr_arg_flag(&a, "fast"));
    const char *dashes[] = {"/dev/null", "--", "--odd-name"};
    CHECK(parse(3, dashes, &a, err) && strcmp(cr_arg(&a, "out"), "--odd-name") == 0);
    const char *none[] = {"--seed", "1"};
    CHECK(!parse(2, none, &a, err) && strstr(err, "required") != NULL);
    const char *missing[] = {"/nonexistent/cutroom/x"};
    CHECK(!parse(1, missing, &a, err) && strstr(err, "does not exist") != NULL);
    const char *badnum[] = {"/dev/null", "--seed", "x1"};
    CHECK(!parse(3, badnum, &a, err) && strstr(err, "whole number") != NULL);
    const char *badfloat[] = {"/dev/null", "--gain", "1,5"};
    CHECK(!parse(3, badfloat, &a, err));
    const char *badchoice[] = {"/dev/null", "--mode", "b"};
    CHECK(!parse(3, badchoice, &a, err) && strstr(err, "a|bb|c") != NULL);
    const char *unknown[] = {"/dev/null", "--nope", "1"};
    CHECK(!parse(3, unknown, &a, err));
    const char *novalue[] = {"/dev/null", "--seed"};
    CHECK(!parse(2, novalue, &a, err) && strstr(err, "needs a value") != NULL);
    const char *extra[] = {"/dev/null", "a", "b"};
    CHECK(!parse(3, extra, &a, err));
    const char *posopt[] = {"--in", "/dev/null"};
    CHECK(!parse(2, posopt, &a, err)); /* a positional is not an option */
}

static void test_every_tool_is_well_formed(void)
{
    CHECK(cr_tool_count >= 12);
    for (size_t i = 0; i < cr_tool_count; i++) {
        const struct cr_tool *t = cr_tools[i];
        CHECK(t->name != NULL && t->group != NULL && t->summary != NULL && t->run != NULL);
        CHECK(t->param_count <= CR_MAX_PARAMS && cr_tool_find(t->name) == t);
        CHECK(strlen(t->summary) > 10 && strcmp(t->summary, "placeholder") != 0);
        bool optional_positional = false;
        for (size_t k = 0; k < t->param_count; k++) {
            const struct cr_param *p = &t->params[k];
            CHECK(p->name != NULL && p->help != NULL && strlen(p->help) > 3);
            CHECK(p->kind != CR_K_CHOICE || p->choices != NULL);
            /* a default must pass its own check (files may not exist yet) */
            char err[CR_ERR];
            CHECK(p->def == NULL || p->kind == CR_K_FILE_IN || cr_param_check(p, p->def, err));
            /* a required argument after an optional one could never be given */
            CHECK(!(p->positional && p->required && optional_positional));
            optional_positional = optional_positional || (p->positional && !p->required);
            for (size_t j = 0; j < k; j++) {
                CHECK(strcmp(t->params[j].name, p->name) != 0);
            }
        }
        /* tools of one group are listed together */
        for (size_t j = 0; j + 1 < i; j++) {
            CHECK(!(strcmp(cr_tools[j]->group, t->group) == 0 && strcmp(cr_tools[i - 1]->group, t->group) != 0));
        }
    }
    CHECK(cr_tool_find("nope") == NULL);
}

static void test_form(void)
{
    static struct cr_form f;
    struct cr_argv argv;
    char err[CR_ERR] = "";
    size_t bad = 99;
    cr_form_init(&f, &tool, false);
    CHECK(strcmp(f.value[2], "7") == 0 && strcmp(f.value[4], "a") == 0 && f.value[5][0] == '\0');
    CHECK(!cr_form_command(&f, "/bin/cutroom", &argv, &bad, err) && bad == 0 && strstr(err, "required") != NULL);
    (void)snprintf(f.value[0], CR_FIELD, "/dev/null");
    CHECK(cr_form_command(&f, "/bin/cutroom", &argv, &bad, err));
    CHECK(argv.n == 3 && strcmp(argv.v[0], "/bin/cutroom") == 0 && strcmp(argv.v[1], "demo") == 0);
    cr_argv_free(&argv);
    /* only what differs from the defaults is said */
    (void)snprintf(f.value[2], CR_FIELD, "9");
    (void)snprintf(f.value[6], CR_FIELD, "two words");
    CHECK(cr_form_cycle(&f, 5, 1) && strcmp(f.value[5], "1") == 0);
    CHECK(cr_form_cycle(&f, 4, 1) && strcmp(f.value[4], "bb") == 0);
    CHECK(cr_form_cycle(&f, 4, 1) && cr_form_cycle(&f, 4, 1) && strcmp(f.value[4], "a") == 0);
    CHECK(cr_form_cycle(&f, 4, -1) && strcmp(f.value[4], "c") == 0);
    CHECK(!cr_form_cycle(&f, 2, 1));
    CHECK(cr_form_command(&f, "/bin/cutroom", &argv, &bad, err));
    const char *want[] = {"/bin/cutroom", "demo", "/dev/null", "--seed", "9", "--mode", "c", "--fast", "--note", "two words"};
    CHECK(argv.n == 10);
    for (size_t i = 0; i < 10 && i < argv.n; i++) {
        CHECK(strcmp(argv.v[i], want[i]) == 0);
    }
    /* and that command parses back to the same values */
    struct cr_args a;
    CHECK(cr_args_parse(&tool, (int)argv.n - 2, argv.v + 2, &a, err));
    CHECK(cr_arg_int(&a, "seed") == 9 && strcmp(cr_arg(&a, "note"), "two words") == 0 && cr_arg_flag(&a, "fast"));
    cr_argv_free(&argv);
    (void)snprintf(f.value[2], CR_FIELD, "nine");
    CHECK(!cr_form_command(&f, "/bin/cutroom", &argv, &bad, err) && bad == 2);
    (void)snprintf(f.value[2], CR_FIELD, "7");
    (void)snprintf(f.value[0], CR_FIELD, "/nonexistent/x");
    CHECK(!cr_form_command(&f, "/bin/cutroom", &argv, &bad, err) && bad == 0);
    cr_form_init(&f, &tool, true);
    (void)snprintf(f.value[0], CR_FIELD, "/dev/null");
    CHECK(cr_form_command(&f, "c", &argv, &bad, err) && argv.n == 4 && strcmp(argv.v[1], "worker") == 0);
    cr_argv_free(&argv);
}

static void test_job_lines_and_queue(void)
{
    static struct cr_job job;
    memset(&job, 0, sizeof job);
    cr_job_line(&job, "@progress 3 10");
    CHECK(job.done == 3 && job.total == 10 && job.last[0] == '\0');
    cr_job_line(&job, "working");
    cr_job_line(&job, "");
    CHECK(strcmp(job.last, "working") == 0);
    cr_job_line(&job, "error: no such clip");
    cr_job_line(&job, "cleanup done");
    CHECK(strcmp(job.last, "error: no such clip") == 0); /* the reason stays on show */
    cr_job_line(&job, "@progress 10 10");
    CHECK(job.done == 10);

    /* real children: one at a time, in order, output and status collected */
    static struct cr_jobs jobs;
    char dir[] = "/tmp/cutroom-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    cr_jobs_init(&jobs, dir);
    const char *scripts[3] = {"echo first; echo '@progress 1 2' >&2; sleep 0.2; echo last-of-one", "echo error: boom >&2; exit 3",
                              "sleep 30"};
    for (int i = 0; i < 3; i++) {
        struct cr_argv a;
        cr_argv_init(&a);
        cr_argv_adds(&a, "sh", "-c", scripts[i], (char *)NULL);
        CHECK(cr_jobs_add(&jobs, i == 0 ? "one" : i == 1 ? "two" : "three", &a) != NULL);
    }
    CHECK(cr_jobs_count(&jobs, CR_JOB_WAITING) == 3 && cr_jobs_fd(&jobs) == -1);
    double end = cr_now() + 60.0; /* generous: the machine may be busy */
    bool overlapped = false;
    while (cr_now() < end && jobs.v[2].state != CR_JOB_RUNNING) {
        (void)cr_jobs_pump(&jobs);
        overlapped = overlapped || cr_jobs_count(&jobs, CR_JOB_RUNNING) > 1;
        (void)usleep(20000);
    }
    CHECK(!overlapped);
    CHECK(jobs.v[0].state == CR_JOB_DONE && strcmp(jobs.v[0].last, "last-of-one") == 0 && jobs.v[0].total == 2);
    CHECK(jobs.v[1].state == CR_JOB_FAILED && strcmp(jobs.v[1].last, "error: boom") == 0);
    CHECK(jobs.v[2].state == CR_JOB_RUNNING && cr_jobs_fd(&jobs) >= 0);
    cr_jobs_cancel(&jobs, &jobs.v[2]);
    end = cr_now() + 30.0;
    while (cr_now() < end && jobs.v[2].pid > 0) {
        (void)cr_jobs_pump(&jobs);
        (void)usleep(20000);
    }
    CHECK(jobs.v[2].state == CR_JOB_CANCELLED && jobs.v[2].pid == 0);
    char *log = cr_read_file(jobs.v[0].log_path, NULL, (char[CR_ERR]){0});
    CHECK(log != NULL && strstr(log, "first\n") != NULL && strstr(log, "[done after") != NULL &&
          strstr(log, "\n@progress") == NULL);
    free(log);
    for (size_t i = 0; i < 3; i++) {
        (void)unlink(jobs.v[i].log_path);
    }
    cr_jobs_shutdown(&jobs);
    CHECK(rmdir(dir) == 0);
}

static void test_util(void)
{
    struct cr_rng a;
    struct cr_rng b;
    cr_rng_seed(&a, 7);
    cr_rng_seed(&b, 7);
    bool same = true;
    double lo = 1.0;
    double hi = 0.0;
    int counts[3] = {0, 0, 0};
    const double w[3] = {1.0, 0.0, 3.0};
    for (int i = 0; i < 20000; i++) {
        double x = cr_rng_unit(&a);
        same = same && x == cr_rng_unit(&b);
        lo = x < lo ? x : lo;
        hi = x > hi ? x : hi;
        counts[cr_rng_weighted(&a, w, 3)]++;
        (void)cr_rng_weighted(&b, w, 3);
        CHECK(cr_rng_index(&a, 5) < 5);
        (void)cr_rng_index(&b, 5);
    }
    CHECK(same && lo >= 0.0 && hi < 1.0 && lo < 0.01 && hi > 0.99);
    CHECK(counts[1] == 0 && counts[2] > 2 * counts[0] && counts[0] > 4000);
    cr_rng_seed(&b, 8);
    CHECK(cr_rng_next(&a) != cr_rng_next(&b));
    CHECK(cr_hash_str("a", CR_HASH_START) != cr_hash_str("b", CR_HASH_START));
    CHECK(cr_hash_str("a", CR_HASH_START) == cr_hash_str("a", CR_HASH_START));
    char out[CR_PATH];
    CHECK(cr_join(out, "/a", "b") && strcmp(out, "/a/b") == 0 && cr_join(out, "/a/", "b") && strcmp(out, "/a/b") == 0);
    cr_dirname("/a/b/c.mp4", out);
    CHECK(strcmp(out, "/a/b") == 0);
    cr_dirname("c.mp4", out);
    CHECK(strcmp(out, ".") == 0 && strcmp(cr_basename("/a/b/c.mp4"), "c.mp4") == 0);
    CHECK(setenv("HOME", "/home/u", 1) == 0);
    cr_expand("~/x", out);
    CHECK(strcmp(out, "/home/u/x") == 0);
    cr_expand("~x", out);
    CHECK(strcmp(out, "~x") == 0);
    CHECK(cr_clamp(5, 0, 1) == 1 && cr_clamp(-5, 0, 1) == 0 && cr_file_size("/nonexistent/x") == -1);
}

/* The manifest of the Python workers, when the package has them, describes tools the same way. */
static void test_workers_manifest(void)
{
    const char *root = getenv("CUTROOM_ROOT");
    char dir[CR_PATH];
    static struct cr_workers w;
    char err[CR_ERR] = "";
    CHECK(root != NULL);
    if (root == NULL || !cr_join(dir, root, "workers") || !cr_exists(dir)) {
        return;
    }
    CHECK(setenv("CUTROOM_WORKERS", dir, 1) == 0);
    CHECK(cr_workers_load(&w, err));
    CHECK(w.n >= 5 && cr_worker_find(&w, "matte") != NULL && cr_worker_find(&w, "nope") == NULL);
    for (size_t i = 0; i < w.n; i++) {
        char script[CR_PATH];
        CHECK(cr_join(script, dir, w.v[i].script) && cr_exists(script));
        CHECK(strchr(w.v[i].script, '/') == NULL && w.v[i].tool.param_count > 0 && w.v[i].tool.run == NULL);
    }
    char python[CR_PATH];
    CHECK(setenv("CUTROOM_PYTHON_VISION", "/opt/venv/bin/python", 1) == 0);
    cr_worker_python("vision", python);
    CHECK(strcmp(python, "/opt/venv/bin/python") == 0);
    cr_worker_python("none", python);
    CHECK(strcmp(python, "python3") == 0);
    cr_workers_free(&w);
    CHECK(setenv("CUTROOM_WORKERS", "/nonexistent/cutroom", 1) == 0);
    CHECK(!cr_workers_load(&w, err));
    cr_workers_free(&w);
}

int main(void)
{
    test_args();
    test_guard();
    test_every_tool_is_well_formed();
    test_form();
    test_job_lines_and_queue();
    test_util();
    test_workers_manifest();
    CHECK(ran == 0);
    return check_result("test_core");
}
