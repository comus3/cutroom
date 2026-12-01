#include "tui.h"

#include <curses.h>
#include <dirent.h>
#include <jansson.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "form.h"
#include "jobs.h"
#include "tools.h"
#include "workers.h"

enum focus { F_TOOLS, F_FORM, F_JOBS };
enum { C_ACCENT = 1, C_OK, C_BAD, C_WARN };

struct entry {
    const struct cr_tool *tool;
    bool worker;
    bool gpu;
};

struct ui {
    struct entry *entries;
    size_t entry_count;
    struct cr_form *forms; /* one per entry: what was typed stays when moving around */
    size_t tool;
    size_t field;
    size_t job;
    enum focus focus;
    struct cr_jobs jobs;
    struct cr_workers workers;
    char self[CR_PATH];
    char project[CR_PATH];
    char facts[200];
    char message[CR_ERR];
    bool message_bad;
    bool editing;
    char edit[CR_FIELD];
    size_t cursor;
    bool viewing_log;
    long log_scroll; /* lines up from the end */
    bool quit_armed;
};

static volatile sig_atomic_t interrupted;

static void on_signal(int signo)
{
    (void)signo;
    interrupted = 1;
}

/* -- project facts ------------------------------------------------------------------------- */

static void read_facts(struct ui *ui)
{
    char song[64] = "no song.json";
    char clips[64] = "no clips.json";
    char plan[64] = "no plan.json";
    json_t *j = json_load_file("song.json", 0, NULL);
    if (json_is_object(j)) {
        (void)snprintf(song, sizeof song, "song %.2f bpm", json_number_value(json_object_get(j, "tempo")));
    }
    json_decref(j);
    j = json_load_file("clips.json", 0, NULL);
    if (json_is_array(j)) {
        (void)snprintf(clips, sizeof clips, "%zu clips", json_array_size(j));
    }
    json_decref(j);
    j = json_load_file("plan.json", 0, NULL);
    if (json_is_object(j)) {
        (void)snprintf(plan, sizeof plan, "plan %zu shots", json_array_size(json_object_get(j, "shots")));
    }
    json_decref(j);
    (void)snprintf(ui->facts, sizeof ui->facts, "%s | %s | %s", song, clips, plan);
}

/* -- drawing ------------------------------------------------------------------------------- */

static void text_at(int y, int x, int width, const char *text)
{
    if (width > 0 && y >= 0 && y < LINES && x >= 0 && x < COLS) {
        (void)mvaddnstr(y, x, text, width);
    }
}

static void frame(int y, int x, int h, int w, const char *title, bool active)
{
    if (h < 2 || w < 4) {
        return;
    }
    if (active) {
        (void)attron(COLOR_PAIR(C_ACCENT) | A_BOLD);
    }
    (void)mvhline(y, x + 1, ACS_HLINE, w - 2);
    (void)mvhline(y + h - 1, x + 1, ACS_HLINE, w - 2);
    (void)mvvline(y + 1, x, ACS_VLINE, h - 2);
    (void)mvvline(y + 1, x + w - 1, ACS_VLINE, h - 2);
    (void)mvaddch(y, x, ACS_ULCORNER);
    (void)mvaddch(y, x + w - 1, ACS_URCORNER);
    (void)mvaddch(y + h - 1, x, ACS_LLCORNER);
    (void)mvaddch(y + h - 1, x + w - 1, ACS_LRCORNER);
    (void)mvaddch(y, x + 2, ' ');
    text_at(y, x + 3, w - 6, title);
    (void)addch(' ');
    if (active) {
        (void)attroff(COLOR_PAIR(C_ACCENT) | A_BOLD);
    }
}

/* Text over several lines, broken at spaces. Returns the lines used. */
static int wrapped(int y, int x, int width, int max_lines, const char *text)
{
    int lines = 0;
    size_t len = strlen(text);
    size_t pos = 0;
    while (pos < len && lines < max_lines && width > 0) {
        size_t take = len - pos < (size_t)width ? len - pos : (size_t)width;
        const char *nl = memchr(text + pos, '\n', take);
        if (nl != NULL) {
            take = (size_t)(nl - (text + pos));
        } else if (pos + take < len) {
            size_t cut = take;
            while (cut > 0 && text[pos + cut] != ' ') {
                cut--;
            }
            take = cut > 0 ? cut : take;
        }
        (void)mvaddnstr(y + lines, x, text + pos, (int)take);
        pos += take;
        while (pos < len && (text[pos] == ' ' || text[pos] == '\n')) {
            pos++;
            if (text[pos - 1] == '\n') {
                break;
            }
        }
        lines++;
    }
    return lines;
}

static void draw_tools(const struct ui *ui, int y, int x, int h, int w)
{
    frame(y, x, h, w, "Tools", ui->focus == F_TOOLS);
    /* rows: a header before the first tool of each group */
    int rows = h - 2;
    int total = 0;
    int selected_row = 0;
    for (size_t i = 0; i < ui->entry_count; i++) {
        if (i == 0 || strcmp(ui->entries[i].tool->group, ui->entries[i - 1].tool->group) != 0) {
            total++;
        }
        if (i == ui->tool) {
            selected_row = total;
        }
        total++;
    }
    int top = selected_row >= rows ? selected_row - rows + 1 : 0;
    int row = 0;
    for (size_t i = 0; i < ui->entry_count; i++) {
        const struct cr_tool *t = ui->entries[i].tool;
        if (i == 0 || strcmp(t->group, ui->entries[i - 1].tool->group) != 0) {
            if (row >= top && row - top < rows) {
                (void)attron(A_BOLD);
                text_at(y + 1 + row - top, x + 1, w - 2, t->group);
                (void)attroff(A_BOLD);
            }
            row++;
        }
        if (row >= top && row - top < rows) {
            if (i == ui->tool) {
                (void)attron(ui->focus == F_TOOLS ? A_REVERSE : A_BOLD | COLOR_PAIR(C_ACCENT));
            }
            (void)mvhline(y + 1 + row - top, x + 1, ' ', w - 2);
            text_at(y + 1 + row - top, x + 3, w - 4, t->name);
            if (i == ui->tool) {
                (void)attroff(A_REVERSE | A_BOLD | COLOR_PAIR(C_ACCENT));
            }
        }
        row++;
    }
}

static void draw_form(const struct ui *ui, int y, int x, int h, int w)
{
    const struct entry *e = &ui->entries[ui->tool];
    const struct cr_form *form = &ui->forms[ui->tool];
    char title[96];
    (void)snprintf(title, sizeof title, "%s%s%s", e->worker ? "worker " : "", e->tool->name,
                   e->gpu ? "  (GPU)" : e->tool->mem_cap != NULL ? "  (heavy)" : "");
    frame(y, x, h, w, title, ui->focus == F_FORM);
    int inner = w - 4;
    int line = y + 1;
    line += wrapped(line, x + 2, inner, 2, e->tool->summary);
    line++;
    int help_lines = 3;
    int rows = y + h - 1 - help_lines - line; /* rows left for fields */
    int name_w = 14;
    int value_w = inner - name_w - 13;
    size_t count = e->tool->param_count;
    size_t top = rows > 0 && ui->field >= (size_t)rows ? ui->field - (size_t)rows + 1 : 0;
    for (size_t i = top; i < count && (int)(i - top) < rows && value_w > 4; i++) {
        const struct cr_param *p = &e->tool->params[i];
        int ry = line + (int)(i - top);
        bool selected = i == ui->field && ui->focus == F_FORM;
        const char *value = selected && ui->editing ? ui->edit : form->value[i];
        if (selected) {
            (void)attron(A_BOLD);
        }
        text_at(ry, x + 2, name_w, p->name);
        if (selected) {
            (void)attroff(A_BOLD);
        }
        if (p->kind == CR_K_FLAG) {
            text_at(ry, x + 2 + name_w, 4, value[0] != '\0' ? "[x]" : "[ ]");
        } else {
            size_t len = strlen(value);
            /* the end of a long value is what matters while typing */
            size_t skip = len > (size_t)value_w - 1 ? len - ((size_t)value_w - 1) : 0;
            if (selected && ui->editing && ui->cursor < skip) {
                skip = ui->cursor;
            }
            if (selected) {
                (void)attron(ui->editing ? A_UNDERLINE : A_REVERSE);
            }
            (void)mvhline(ry, x + 2 + name_w, ' ', value_w);
            text_at(ry, x + 2 + name_w, value_w, value + skip);
            if (selected) {
                (void)attroff(A_UNDERLINE | A_REVERSE);
            }
        }
        const char *tag = p->required ? "required" : p->kind == CR_K_CHOICE ? "< >" : "";
        if (p->required && form->value[i][0] == '\0') {
            (void)attron(COLOR_PAIR(C_WARN));
        } else {
            (void)attron(A_DIM);
        }
        text_at(ry, x + 3 + name_w + value_w, 10, tag);
        (void)attroff(COLOR_PAIR(C_WARN) | A_DIM);
    }
    if (ui->field < count && h > 8) {
        const struct cr_param *p = &e->tool->params[ui->field];
        char help[600];
        (void)snprintf(help, sizeof help, "%s%s%s%s", p->help, p->kind == CR_K_CHOICE ? "  One of: " : "",
                       p->kind == CR_K_CHOICE ? p->choices : "", p->positional ? "  (argument)" : "");
        (void)attron(A_DIM);
        (void)wrapped(y + h - 1 - help_lines, x + 2, inner, help_lines, help);
        (void)attroff(A_DIM);
    }
}

static const char *state_word(enum cr_job_state s)
{
    switch (s) {
    case CR_JOB_WAITING:
        return "waiting";
    case CR_JOB_RUNNING:
        return "running";
    case CR_JOB_DONE:
        return "done";
    case CR_JOB_FAILED:
        return "FAILED";
    case CR_JOB_CANCELLED:
        break;
    }
    return "stopped";
}

static void draw_jobs(const struct ui *ui, int y, int x, int h, int w)
{
    char title[96];
    (void)snprintf(title, sizeof title, "Jobs: %zu running, %zu waiting, %zu done, %zu failed",
                   cr_jobs_count(&ui->jobs, CR_JOB_RUNNING), cr_jobs_count(&ui->jobs, CR_JOB_WAITING),
                   cr_jobs_count(&ui->jobs, CR_JOB_DONE), cr_jobs_count(&ui->jobs, CR_JOB_FAILED));
    frame(y, x, h, w, title, ui->focus == F_JOBS);
    int rows = h - 2;
    size_t n = ui->jobs.n;
    if (n == 0) {
        (void)attron(A_DIM);
        text_at(y + 1, x + 2, w - 4, "Nothing queued. Fill a tool's form and press r: jobs run one at a time, in order.");
        (void)attroff(A_DIM);
        return;
    }
    size_t top = n > (size_t)rows ? n - (size_t)rows : 0;
    if (ui->focus == F_JOBS && ui->job < top) {
        top = ui->job;
    }
    for (size_t i = top; i < n && (int)(i - top) < rows; i++) {
        const struct cr_job *job = &ui->jobs.v[i];
        int ry = y + 1 + (int)(i - top);
        char head[64];
        bool selected = ui->focus == F_JOBS && i == ui->job;
        (void)snprintf(head, sizeof head, "#%-3d %-11.11s %-8s", job->id, job->title, state_word(job->state));
        int pair = job->state == CR_JOB_DONE ? C_OK : job->state == CR_JOB_FAILED ? C_BAD
                 : job->state == CR_JOB_RUNNING ? C_ACCENT : 0;
        if (selected) {
            (void)attron(A_REVERSE);
            (void)mvhline(ry, x + 1, ' ', w - 2);
        }
        (void)attron(COLOR_PAIR(pair));
        text_at(ry, x + 2, 26, head);
        (void)attroff(COLOR_PAIR(pair));
        int col = x + 29;
        if (job->state == CR_JOB_RUNNING && job->total > 0) {
            char bar[48];
            size_t fill = job->done * 20 / job->total;
            fill = fill > 20 ? 20 : fill;
            for (size_t k = 0; k < 20; k++) {
                bar[k] = k < fill ? '#' : '.';
            }
            (void)snprintf(bar + 20, sizeof bar - 20, " %3zu%%", fill * 5 > 100 ? (size_t)100 : job->done * 100 / job->total % 1000);
            text_at(ry, col, 26, bar);
            col += 27;
        }
        text_at(ry, col, x + w - 2 - col, job->last);
        if (selected) {
            (void)attroff(A_REVERSE);
        }
    }
}

static void draw_log(const struct ui *ui)
{
    const struct cr_job *job = &ui->jobs.v[ui->job];
    char title[CR_PATH + 64];
    char err[CR_ERR];
    (void)snprintf(title, sizeof title, "Log of #%d %s (%s)   %.200s", job->id, job->title, state_word(job->state),
                   job->log_path);
    frame(0, 0, LINES - 1, COLS, title, true);
    size_t len = 0;
    char *text = job->log_path[0] != '\0' ? cr_read_file(job->log_path, &len, err) : NULL;
    int rows = LINES - 3;
    if (text == NULL) {
        text_at(1, 2, COLS - 4, job->state == CR_JOB_WAITING ? "This job has not started yet." : "No log.");
    } else {
        /* count lines, then show the window ending log_scroll lines above the end */
        long lines = 0;
        for (size_t i = 0; i < len; i++) {
            lines += text[i] == '\n' ? 1 : 0;
        }
        long first = lines - rows - ui->log_scroll;
        first = first < 0 ? 0 : first;
        long n = 0;
        const char *p = text;
        while (p != NULL && *p != '\0' && n < first + rows) {
            const char *nl = strchr(p, '\n');
            int w = nl != NULL ? (int)(nl - p) : (int)strlen(p);
            if (n >= first) {
                text_at(1 + (int)(n - first), 2, w < COLS - 4 ? w : COLS - 4, p);
            }
            p = nl != NULL ? nl + 1 : NULL;
            n++;
        }
        free(text);
    }
    (void)attron(A_DIM);
    text_at(LINES - 1, 1, COLS - 2, "Up/Down PgUp/PgDn scroll   End newest   x stop the job   q or Esc back");
    (void)attroff(A_DIM);
}

static void draw(const struct ui *ui)
{
    (void)erase();
    if (LINES < 16 || COLS < 70) {
        text_at(0, 0, COLS, "cutroom needs a terminal of at least 70 x 16");
        (void)refresh();
        return;
    }
    if (ui->viewing_log && ui->job < ui->jobs.n) {
        draw_log(ui);
        (void)refresh();
        return;
    }
    (void)attron(COLOR_PAIR(C_ACCENT) | A_BOLD);
    text_at(0, 1, 8, "cutroom");
    (void)attroff(COLOR_PAIR(C_ACCENT) | A_BOLD);
    text_at(0, 10, COLS / 2 - 10, ui->project);
    int facts_len = (int)strlen(ui->facts);
    (void)attron(A_DIM);
    text_at(0, COLS - 1 - facts_len > COLS / 2 ? COLS - 1 - facts_len : COLS / 2, COLS / 2, ui->facts);
    (void)attroff(A_DIM);
    int jobs_h = LINES / 4 < 5 ? 5 : LINES / 4 > 10 ? 10 : LINES / 4;
    int main_h = LINES - 3 - jobs_h;
    int tools_w = 20;
    draw_tools(ui, 1, 0, main_h, tools_w);
    draw_form(ui, 1, tools_w, main_h, COLS - tools_w);
    draw_jobs(ui, 1 + main_h, 0, jobs_h, COLS);
    if (ui->message[0] != '\0') {
        (void)attron(COLOR_PAIR(ui->message_bad ? C_BAD : C_OK) | A_BOLD);
        text_at(LINES - 2, 1, COLS - 2, ui->message);
        (void)attroff(COLOR_PAIR(C_BAD) | COLOR_PAIR(C_OK) | A_BOLD);
    }
    const char *keys = ui->editing ? "Enter keep   Esc cancel   Tab complete a path   Ctrl-U clear"
                     : ui->focus == F_TOOLS ? "Up/Down tool   Enter or Right its form   Tab next pane   r run   R run + overwrite   q quit"
                     : ui->focus == F_FORM ? "Up/Down field   Enter edit   Space toggle/cycle   r run   R run + overwrite   Esc tools   Tab next pane   q quit"
                     : "Up/Down job   Enter log   x stop   Tab next pane   q quit";
    (void)attron(A_DIM);
    text_at(LINES - 1, 1, COLS - 2, keys);
    (void)attroff(A_DIM);
    if (ui->editing) {
        /* the cursor sits in the field being typed (same geometry as draw_form) */
        const struct cr_form *form = &ui->forms[ui->tool];
        int inner = COLS - tools_w - 4;
        int value_w = inner - 14 - 13;
        int summary_lines = (int)strlen(form->tool->summary) > inner ? 2 : 1;
        int line = 2 + summary_lines + 1;
        int rows = 1 + main_h - 1 - 3 - line;
        size_t top = rows > 0 && ui->field >= (size_t)rows ? ui->field - (size_t)rows + 1 : 0;
        size_t len = strlen(ui->edit);
        size_t skip = len > (size_t)value_w - 1 ? len - ((size_t)value_w - 1) : 0;
        skip = ui->cursor < skip ? ui->cursor : skip;
        (void)curs_set(1);
        (void)move(line + (int)(ui->field - top), tools_w + 2 + 14 + (int)(ui->cursor - skip));
    } else {
        (void)curs_set(0);
    }
    (void)refresh();
}

/* -- actions ------------------------------------------------------------------------------- */

static void say(struct ui *ui, bool bad, const char *text)
{
    (void)snprintf(ui->message, sizeof ui->message, "%s", text);
    ui->message_bad = bad;
}

static void run_selected(struct ui *ui, bool overwrite)
{
    struct cr_argv argv;
    char err[CR_ERR] = "";
    size_t bad = 0;
    const struct entry *e = &ui->entries[ui->tool];
    if (!cr_form_command(&ui->forms[ui->tool], ui->self, &argv, &bad, err)) {
        ui->field = bad;
        ui->focus = F_FORM;
        say(ui, true, err);
        return;
    }
    if (overwrite) {
        cr_argv_add(&argv, "--overwrite");
    }
    const struct cr_job *job = cr_jobs_add(&ui->jobs, e->tool->name, &argv);
    if (job == NULL) {
        cr_argv_free(&argv);
        say(ui, true, "the queue is full: wait for a job to finish");
        return;
    }
    char text[CR_ERR];
    (void)snprintf(text, sizeof text, "queued #%d: cutroom %.400s", job->id, job->command);
    say(ui, false, text);
}

/* Completes the path being typed as far as the directory's names agree. */
static void complete_path(struct ui *ui)
{
    char path[CR_PATH];
    char dir[CR_PATH];
    cr_expand(ui->edit, path);
    const char *slash = strrchr(path, '/');
    const char *stem = slash != NULL ? slash + 1 : path;
    if (slash == NULL) {
        (void)snprintf(dir, sizeof dir, ".");
    } else if (slash == path) {
        (void)snprintf(dir, sizeof dir, "/");
    } else {
        (void)snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    }
    struct dirent **list = NULL;
    int n = scandir(dir, &list, NULL, alphasort);
    char common[256] = "";
    int matches = 0;
    size_t stem_len = strlen(stem);
    for (int i = 0; i < n; i++) {
        const char *name = list[i]->d_name;
        if (strncmp(name, stem, stem_len) == 0 && (name[0] != '.' || stem[0] == '.') && strlen(name) < sizeof common) {
            if (matches == 0) {
                (void)snprintf(common, sizeof common, "%s", name);
            } else {
                size_t k = 0;
                while (common[k] != '\0' && common[k] == name[k]) {
                    k++;
                }
                common[k] = '\0';
            }
            matches++;
        }
        free(list[i]);
    }
    free(list);
    if (matches == 0 || strlen(common) <= stem_len) {
        if (matches > 1) {
            char text[64];
            (void)snprintf(text, sizeof text, "%d names start like that", matches);
            say(ui, false, text);
        }
        return;
    }
    char done[CR_FIELD + 300];
    char full[CR_PATH];
    struct stat st;
    /* keep what the user typed before the name (a ~ stays a ~) */
    size_t typed_dir = strlen(ui->edit) - stem_len;
    int w = snprintf(done, sizeof done, "%.*s%s", (int)typed_dir, ui->edit, common);
    if (w > 0 && cr_join(full, dir, common) && matches == 1 && stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
        w += snprintf(done + w, sizeof done - (size_t)w, "/");
    }
    if (w > 0 && (size_t)w < CR_FIELD) {
        memcpy(ui->edit, done, (size_t)w + 1);
        ui->cursor = (size_t)w;
    }
}

static void key_editing(struct ui *ui, int ch)
{
    struct cr_form *form = &ui->forms[ui->tool];
    const struct cr_param *p = &form->tool->params[ui->field];
    size_t len = strlen(ui->edit);
    if (ch == '\n' || ch == KEY_ENTER) {
        (void)snprintf(form->value[ui->field], CR_FIELD, "%s", ui->edit);
        ui->editing = false;
        char err[CR_ERR] = "";
        if (ui->edit[0] != '\0' && !cr_param_check(p, ui->edit, err)) {
            say(ui, true, err); /* kept as typed: the user may be about to create that file */
        } else {
            ui->message[0] = '\0';
        }
    } else if (ch == 27) {
        ui->editing = false;
    } else if (ch == '\t') {
        if (p->kind == CR_K_FILE_IN || p->kind == CR_K_FILE_OUT || p->kind == CR_K_DIR) {
            complete_path(ui);
        }
    } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
        if (ui->cursor > 0) {
            memmove(ui->edit + ui->cursor - 1, ui->edit + ui->cursor, len - ui->cursor + 1);
            ui->cursor--;
        }
    } else if (ch == KEY_DC) {
        if (ui->cursor < len) {
            memmove(ui->edit + ui->cursor, ui->edit + ui->cursor + 1, len - ui->cursor);
        }
    } else if (ch == KEY_LEFT) {
        ui->cursor -= ui->cursor > 0 ? 1U : 0U;
    } else if (ch == KEY_RIGHT) {
        ui->cursor += ui->cursor < len ? 1U : 0U;
    } else if (ch == KEY_HOME || ch == 1) {
        ui->cursor = 0;
    } else if (ch == KEY_END || ch == 5) {
        ui->cursor = len;
    } else if (ch == 21) { /* Ctrl-U */
        ui->edit[0] = '\0';
        ui->cursor = 0;
    } else if (ch >= 32 && ch < 127 && len + 1 < CR_FIELD) {
        memmove(ui->edit + ui->cursor + 1, ui->edit + ui->cursor, len - ui->cursor + 1);
        ui->edit[ui->cursor++] = (char)ch;
    }
}

static void start_edit(struct ui *ui)
{
    struct cr_form *form = &ui->forms[ui->tool];
    const struct cr_param *p = &form->tool->params[ui->field];
    if (p->kind == CR_K_FLAG || p->kind == CR_K_CHOICE) {
        (void)cr_form_cycle(form, ui->field, 1);
        return;
    }
    (void)snprintf(ui->edit, sizeof ui->edit, "%s", form->value[ui->field]);
    ui->cursor = strlen(ui->edit);
    ui->editing = true;
}

static void key_log(struct ui *ui, int ch)
{
    if (ch == 'q' || ch == 27 || ch == KEY_LEFT) {
        ui->viewing_log = false;
    } else if (ch == KEY_UP) {
        ui->log_scroll++;
    } else if (ch == KEY_DOWN) {
        ui->log_scroll -= ui->log_scroll > 0 ? 1 : 0;
    } else if (ch == KEY_PPAGE) {
        ui->log_scroll += LINES - 4;
    } else if (ch == KEY_NPAGE) {
        ui->log_scroll = ui->log_scroll > LINES - 4 ? ui->log_scroll - (LINES - 4) : 0;
    } else if (ch == KEY_END) {
        ui->log_scroll = 0;
    } else if (ch == 'x') {
        cr_jobs_cancel(&ui->jobs, &ui->jobs.v[ui->job]);
    }
}

/* false = leave. */
static bool key(struct ui *ui, int ch)
{
    if (ch == KEY_RESIZE) {
        return true;
    }
    if (ui->editing) {
        key_editing(ui, ch);
        return true;
    }
    if (ui->viewing_log) {
        key_log(ui, ch);
        return true;
    }
    size_t params = ui->entries[ui->tool].tool->param_count;
    bool busy = cr_jobs_count(&ui->jobs, CR_JOB_RUNNING) + cr_jobs_count(&ui->jobs, CR_JOB_WAITING) > 0;
    if (ch == 'q' || ch == 'Q') {
        if (!busy || ui->quit_armed) {
            return false;
        }
        ui->quit_armed = true;
        say(ui, true, "Jobs are running or waiting: q again stops them and leaves.");
        return true;
    }
    ui->quit_armed = false;
    if (ch == '\t') {
        ui->focus = ui->focus == F_TOOLS ? F_FORM : ui->focus == F_FORM ? F_JOBS : F_TOOLS;
    } else if (ch == KEY_BTAB) {
        ui->focus = ui->focus == F_TOOLS ? F_JOBS : ui->focus == F_FORM ? F_TOOLS : F_FORM;
    } else if (ch == 'r' || ch == KEY_F(5)) {
        run_selected(ui, false);
    } else if (ch == 'R') {
        run_selected(ui, true);
    } else if (ui->focus == F_TOOLS) {
        if (ch == KEY_UP && ui->tool > 0) {
            ui->tool--;
            ui->field = 0;
        } else if (ch == KEY_DOWN && ui->tool + 1 < ui->entry_count) {
            ui->tool++;
            ui->field = 0;
        } else if (ch == '\n' || ch == KEY_ENTER || ch == KEY_RIGHT) {
            ui->focus = F_FORM;
        }
    } else if (ui->focus == F_FORM) {
        struct cr_form *form = &ui->forms[ui->tool];
        if (ch == KEY_UP && ui->field > 0) {
            ui->field--;
        } else if (ch == KEY_DOWN && ui->field + 1 < params) {
            ui->field++;
        } else if ((ch == '\n' || ch == KEY_ENTER) && params > 0) {
            start_edit(ui);
        } else if (ch == ' ' && params > 0) {
            (void)cr_form_cycle(form, ui->field, 1);
        } else if (ch == KEY_RIGHT && params > 0) {
            (void)cr_form_cycle(form, ui->field, 1);
        } else if (ch == KEY_LEFT && params > 0) {
            if (form->tool->params[ui->field].kind == CR_K_CHOICE) {
                (void)cr_form_cycle(form, ui->field, -1);
            } else {
                ui->focus = F_TOOLS;
            }
        } else if (ch == 27) {
            ui->focus = F_TOOLS;
        } else if (ch == KEY_DC || ch == KEY_BACKSPACE) {
            form->value[ui->field][0] = '\0';
        }
    } else {
        if (ch == KEY_UP && ui->job > 0) {
            ui->job--;
        } else if (ch == KEY_DOWN && ui->job + 1 < ui->jobs.n) {
            ui->job++;
        } else if ((ch == '\n' || ch == KEY_ENTER || ch == 'l') && ui->job < ui->jobs.n) {
            ui->viewing_log = true;
            ui->log_scroll = 0;
        } else if (ch == 'x' && ui->job < ui->jobs.n) {
            cr_jobs_cancel(&ui->jobs, &ui->jobs.v[ui->job]);
        } else if (ch == 27) {
            ui->focus = F_TOOLS;
        }
    }
    return true;
}

/* -- setup --------------------------------------------------------------------------------- */

static bool build_entries(struct ui *ui)
{
    char err[CR_ERR];
    bool have_workers = cr_workers_load(&ui->workers, err);
    size_t count = cr_tool_count + (have_workers ? ui->workers.n : 0);
    ui->entries = calloc(count, sizeof *ui->entries);
    ui->forms = calloc(count, sizeof *ui->forms);
    if (ui->entries == NULL || ui->forms == NULL) {
        return false;
    }
    for (size_t i = 0; i < cr_tool_count; i++) {
        ui->entries[ui->entry_count].tool = cr_tools[i];
        ui->entry_count++;
    }
    for (size_t i = 0; have_workers && i < ui->workers.n; i++) {
        ui->entries[ui->entry_count].tool = &ui->workers.v[i].tool;
        ui->entries[ui->entry_count].worker = true;
        ui->entries[ui->entry_count].gpu = ui->workers.v[i].gpu;
        ui->entry_count++;
    }
    /* the tools of one group stay together, the groups in the order they first appear */
    for (size_t i = 1; i < ui->entry_count; i++) {
        struct entry cur = ui->entries[i];
        size_t after = i;
        for (size_t j = i; j-- > 0;) {
            if (strcmp(ui->entries[j].tool->group, cur.tool->group) == 0) {
                after = j + 1;
                break;
            }
        }
        if (after < i) {
            memmove(&ui->entries[after + 1], &ui->entries[after], (i - after) * sizeof cur);
            ui->entries[after] = cur;
        }
    }
    for (size_t i = 0; i < ui->entry_count; i++) {
        cr_form_init(&ui->forms[i], ui->entries[i].tool, ui->entries[i].worker);
    }
    if (!have_workers) {
        say(ui, false, "No Python workers found (models, looks): the built-in tools all work without them.");
    }
    return ui->entry_count > 0;
}

int cr_tui_run(void)
{
    if (isatty(STDIN_FILENO) == 0 || isatty(STDOUT_FILENO) == 0) {
        (void)fputs("cutroom: the terminal UI needs a terminal. Tools run directly: cutroom list\n", stderr);
        return 2;
    }
    struct ui *ui = calloc(1, sizeof *ui);
    if (ui == NULL) {
        return 1;
    }
    ssize_t n = readlink("/proc/self/exe", ui->self, sizeof ui->self - 1);
    if (n <= 0 || getcwd(ui->project, sizeof ui->project) == NULL || !build_entries(ui)) {
        (void)fputs("cutroom: cannot start the terminal UI\n", stderr);
        free(ui->entries);
        free(ui->forms);
        cr_workers_free(&ui->workers);
        free(ui);
        return 1;
    }
    ui->self[n] = '\0';
    cr_jobs_init(&ui->jobs, "build/logs");
    read_facts(ui);
    /* characters only: numbers stay in the C locale (a decimal comma would break every number
     * read from a file or handed to ffmpeg) */
    (void)setlocale(LC_CTYPE, "");
    (void)signal(SIGINT, on_signal);
    (void)signal(SIGTERM, on_signal);
    (void)signal(SIGPIPE, SIG_IGN);
    (void)initscr();
    (void)cbreak();
    (void)noecho();
    (void)keypad(stdscr, TRUE);
    (void)nodelay(stdscr, TRUE);
    (void)set_escdelay(25);
    if (has_colors()) {
        (void)start_color();
        (void)use_default_colors();
        (void)init_pair(C_ACCENT, COLOR_MAGENTA, -1);
        (void)init_pair(C_OK, COLOR_GREEN, -1);
        (void)init_pair(C_BAD, COLOR_RED, -1);
        (void)init_pair(C_WARN, COLOR_YELLOW, -1);
    }
    bool running = true;
    size_t finished = 0;
    while (running && interrupted == 0) {
        draw(ui);
        struct pollfd fds[2] = {{STDIN_FILENO, POLLIN, 0}, {cr_jobs_fd(&ui->jobs), POLLIN, 0}};
        (void)poll(fds, 2, 250);
        (void)cr_jobs_pump(&ui->jobs);
        size_t now_finished = cr_jobs_count(&ui->jobs, CR_JOB_DONE) + cr_jobs_count(&ui->jobs, CR_JOB_FAILED);
        if (now_finished != finished) { /* a job ended: the project's files may have changed */
            finished = now_finished;
            read_facts(ui);
        }
        int ch;
        while (running && (ch = getch()) != ERR) {
            running = key(ui, ch);
        }
    }
    (void)endwin();
    cr_jobs_shutdown(&ui->jobs);
    free(ui->entries);
    free(ui->forms);
    cr_workers_free(&ui->workers);
    free(ui);
    return 0;
}
