#include "plan.h"

#include <jansson.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "dsp.h"

/* One beat of the looped song. */
struct gbeat {
    double t, e, p;
    bool down;
    int bp; /* position in the bar, 0..3 */
};

struct cut {
    long frame;
    double x; /* fractional beat index, < 0 = not on the grid (flash cut, end) */
};

struct range {
    double a, b;
};

/* The footage as the planner sees it. */
struct footage {
    const struct cr_clip *clips;
    const struct cr_clipinfo *info;
    size_t n;
    double m_ref;      /* 90th percentile of all motion */
    double t_ref;      /* how much thumbnails differ from the average one */
    double *sharp_med; /* per clip */
    double *speed;     /* per clip: clip tempo / song tempo, 0 = not usable as synced */
    double *usage;     /* per clip: share of it already used */
    struct range **used;
    size_t *used_n;
};

/* Shot length in beats. Energy pulls toward short cuts. */
static double pick_len(struct cr_rng *rng, double e, bool down, const struct cr_plan_opts *o)
{
    double r = cr_rng_unit(rng);
    if (r < o->p_stutter * (0.3 + e)) {
        return 0.5;
    }
    if (r > 1.0 - o->p_hold * (1.3 - e) && down) {
        static const double hold[4] = {8, 8, 12, 16};
        return hold[cr_rng_index(rng, 4)];
    }
    if (e > 0.66) {
        static const double len[4] = {1, 2, 3, 4};
        static const double w[4] = {6, 5, 1, 2};
        return len[cr_rng_weighted(rng, w, 4)];
    }
    if (e > 0.33) {
        static const double len[6] = {1, 2, 3, 4, 6, 8};
        static const double w[6] = {3, 6, 1, 4, 1, 1};
        return len[cr_rng_weighted(rng, w, 6)];
    }
    static const double len[5] = {2, 3, 4, 6, 8};
    static const double w[5] = {3, 1, 5, 1, 2};
    return len[cr_rng_weighted(rng, w, 5)];
}

static double time_at(const struct gbeat *grid, size_t n, double x)
{
    size_t bi = (size_t)x;
    if (bi + 1 >= n) {
        return grid[n - 1].t;
    }
    return grid[bi].t + (x - (double)bi) * (grid[bi + 1].t - grid[bi].t);
}

static double mean_f(const float *v, size_t a, size_t b)
{
    double s = 0.0;
    for (size_t i = a; i < b; i++) {
        s += (double)v[i];
    }
    return b > a ? s / (double)(b - a) : 0.0;
}

/* How good `need` seconds of a clip from `s` would look after the previous shot. Returns the
 * score and the thumbnail of the middle of the stretch. */
static double score(const struct footage *fo, size_t clip, double s, double need, const float *prev_thumb,
                    const float **thumb)
{
    const struct cr_clipinfo *d = &fo->info[clip];
    size_t i0 = (size_t)(s * CR_CLIP_RATE);
    size_t i1 = (size_t)((s + need) * CR_CLIP_RATE);
    i1 = i1 > i0 ? i1 : i0 + 1;
    i1 = i1 > d->n ? d->n : i1;
    *thumb = NULL;
    if (i0 >= i1) {
        return 0.0;
    }
    double m = fmin(1.5, mean_f(d->motion, i0, i1) / fo->m_ref);
    double sharp_w[64];
    size_t k = 0;
    /* the median over at most 64 evenly spread samples of the stretch */
    for (size_t j = 0; j < 64 && j < i1 - i0; j++) {
        sharp_w[k++] = (double)d->sharp[i0 + j * (i1 - i0) / (i1 - i0 < 64 ? i1 - i0 : 64)];
    }
    double sharp = fmin(1.0, fmax(0.25, cr_median(sharp_w, k) / fo->sharp_med[clip]));
    const float *th = d->thumb + (i0 + (i1 - i0) / 2) * CR_THUMB;
    double contrast = 1.0;
    if (prev_thumb != NULL) {
        double diff = 0.0;
        for (size_t j = 0; j < CR_THUMB; j++) {
            diff += fabs((double)th[j] - (double)prev_thumb[j]) / CR_THUMB;
        }
        contrast = 0.3 + fmin(1.0, diff / fo->t_ref);
    }
    *thumb = th;
    return (0.25 + m) * sharp * contrast;
}

static void footage_free(struct footage *fo)
{
    for (size_t i = 0; fo->used != NULL && i < fo->n; i++) {
        free(fo->used[i]);
    }
    free(fo->used);
    free(fo->used_n);
    free(fo->sharp_med);
    free(fo->speed);
    free(fo->usage);
}

static bool footage_init(struct footage *fo, const struct cr_song *song, size_t max_shots)
{
    size_t total = 0;
    for (size_t i = 0; i < fo->n; i++) {
        total += fo->info[i].n;
    }
    double *all = malloc((total > 0 ? total : 1) * sizeof *all);
    double *tile = calloc(CR_THUMB, sizeof *tile);
    fo->sharp_med = calloc(fo->n, sizeof *fo->sharp_med);
    fo->speed = calloc(fo->n, sizeof *fo->speed);
    fo->usage = calloc(fo->n, sizeof *fo->usage);
    fo->used = calloc(fo->n, sizeof *fo->used);
    fo->used_n = calloc(fo->n, sizeof *fo->used_n);
    bool ok = all != NULL && tile != NULL && fo->sharp_med != NULL && fo->speed != NULL && fo->usage != NULL &&
              fo->used != NULL && fo->used_n != NULL && total > 0;
    size_t k = 0;
    for (size_t i = 0; ok && i < fo->n; i++) {
        const struct cr_clipinfo *d = &fo->info[i];
        fo->used[i] = calloc(max_shots + 1, sizeof **fo->used);
        ok = fo->used[i] != NULL;
        for (size_t j = 0; ok && j < d->n; j++) {
            all[k++] = (double)d->motion[j];
            for (size_t t = 0; t < CR_THUMB; t++) {
                tile[t] += (double)d->thumb[j * CR_THUMB + t] / (double)total;
            }
        }
    }
    if (ok) {
        fo->m_ref = cr_percentile(all, k, 90.0);
        fo->m_ref = fo->m_ref > 0.0 ? fo->m_ref : 1e-3;
        double dev = 0.0;
        for (size_t i = 0; i < fo->n; i++) {
            const struct cr_clipinfo *d = &fo->info[i];
            for (size_t j = 0; j < d->n; j++) {
                for (size_t t = 0; t < CR_THUMB; t++) {
                    dev += fabs((double)d->thumb[j * CR_THUMB + t] - tile[t]);
                }
            }
            size_t m = 0;
            for (size_t j = 0; j < d->n; j++) {
                all[m++] = (double)d->sharp[j];
            }
            double med = cr_median(all, m);
            fo->sharp_med[i] = med > 0.0 ? med : 1e-6;
            /* synced footage: only small, invisible speed changes */
            double sp = d->beat_count >= 4 && song->period > 0.0 ? d->ibi / song->period : 0.0;
            fo->speed[i] = sp > 0.9 && sp < 1.1 ? sp : 0.0;
        }
        fo->t_ref = dev / ((double)total * CR_THUMB);
        fo->t_ref = fo->t_ref > 0.0 ? fo->t_ref : 1e-3;
    }
    free(all);
    free(tile);
    return ok;
}

struct cand {
    size_t clip;
    double start;
    bool sync;
    double sc;
    const float *thumb;
};

/* Starts of synced stretches that would put a clip beat of the right bar position on the shot's
 * beat. Returns how many were written (at most cap). */
static size_t synced_candidates(const struct footage *fo, size_t last, int bp, double frac, double delta,
                                double need, double trim, struct cand *out, size_t cap)
{
    size_t n = 0;
    for (size_t c = 0; c < fo->n; c++) {
        const struct cr_clipinfo *d = &fo->info[c];
        double sp = fo->speed[c];
        if (sp <= 0.0 || c == last) {
            continue;
        }
        double cneed = need * sp;
        for (size_t j = 0; j + 1 < d->beat_count && n < cap; j++) {
            if (d->beats[j].bar_pos != bp) {
                continue;
            }
            double t = d->beats[j].t;
            double s0 = t + frac * (d->beats[j + 1].t - t) - delta * sp;
            /* the synced stretch must cover the whole shot */
            if (s0 >= trim && s0 + cneed <= fo->clips[c].duration - trim &&
                d->beats[d->beat_count - 1].t >= s0 + cneed - 0.6) {
                out[n].clip = c;
                out[n].start = s0;
                out[n].sync = true;
                n++;
            }
        }
    }
    return n;
}

bool cr_plan_make(const struct cr_song *song, const struct cr_clip *clips, const struct cr_clipinfo *info,
                  size_t count, const struct cr_plan_opts *o, struct cr_plan *out, struct cr_plan_stats *stats,
                  char err[CR_ERR])
{
    memset(out, 0, sizeof *out);
    memset(stats, 0, sizeof *stats);
    if (count == 0 || song->count < 2 || o->fps <= 0 || o->length <= 0.0) {
        return CR_FAIL(err, count == 0 ? "no usable clips" : "nothing to plan (song or length)");
    }
    /* 1. the beats of the looped song up to the wanted length */
    size_t loops = (size_t)ceil(o->length / song->duration) + 1;
    size_t gcap = loops * song->count;
    struct gbeat *grid = calloc(gcap, sizeof *grid);
    struct cut *cuts = calloc(2 * gcap + 4, sizeof *cuts);
    struct cut *all = calloc(4 * gcap + 8, sizeof *all);
    if (grid == NULL || cuts == NULL || all == NULL) {
        free(grid);
        free(cuts);
        free(all);
        return CR_FAIL(err, "out of memory");
    }
    size_t gn = 0;
    for (size_t k = 0; k < loops; k++) {
        for (size_t i = 0; i < song->count; i++) {
            double t = song->beats[i] + (double)k * song->duration;
            if (t >= o->length) {
                k = loops;
                break;
            }
            grid[gn].t = t;
            grid[gn].e = song->energy[i];
            grid[gn].p = song->punch[i];
            grid[gn].down = song->downbeat[i];
            grid[gn].bp = (int)((i + 4 - (size_t)song->bar_phase % 4) % 4);
            gn++;
        }
    }
    struct cr_rng rng;
    cr_rng_seed(&rng, o->seed);
    bool ok = gn >= 2;
    size_t cn = 0;
    /* 2. cut points on the grid (x = fractional beat index) */
    for (double x = 0.0; ok && x < (double)(gn - 1);) {
        const struct gbeat *g = &grid[(size_t)x];
        double len = pick_len(&rng, g->e, g->down, o);
        if (len < 1.0) { /* stutter: two half-beat shots, then back on the beat */
            cuts[cn++].x = x;
            cuts[cn++].x = x + 0.5;
            x += 1.0;
        } else {
            cuts[cn++].x = x;
            x += len;
        }
    }
    double end_t = ok ? grid[gn - 1].t : 0.0;
    for (size_t i = 0; i < cn; i++) {
        cuts[i].frame = lround(time_at(grid, gn, cuts[i].x) * o->fps);
    }
    if (cn > 0) {
        cuts[0].frame = 0; /* the video starts with the song, not at the first beat */
    }
    cuts[cn].frame = lround(end_t * o->fps);
    cuts[cn].x = -1.0;
    cn++;
    /* 3. flash cuts: a few frames of another clip on punchy beats */
    size_t an = 0;
    all[an++] = cuts[0];
    for (size_t k = 1; ok && k < cn; k++) {
        struct cut prev = all[an - 1];
        if (cuts[k].frame - prev.frame >= 20 && prev.x >= 0.0) {
            double p = grid[(size_t)prev.x].p;
            if (cr_rng_unit(&rng) < o->p_flash * (0.4 + 1.2 * p)) {
                static const long flash[5] = {2, 3, 3, 4, 5};
                all[an].frame = prev.frame + flash[cr_rng_index(&rng, 5)];
                all[an].x = -1.0;
                an++;
            }
        }
        all[an++] = cuts[k];
    }
    free(cuts);

    /* 4. fill each shot */
    struct footage fo = {clips, info, count, 0, 0, NULL, NULL, NULL, NULL, NULL};
    size_t total_beats = 0;
    for (size_t i = 0; i < count; i++) {
        total_beats += info[i].beat_count;
    }
    size_t ccap = total_beats > 24 ? total_beats : 24;
    struct cand *cands = calloc(ccap, sizeof *cands);
    double *weights = calloc(ccap > count ? ccap : count, sizeof *weights);
    double *lens = calloc(an + 1, sizeof *lens);
    out->shots = calloc(an + 1, sizeof *out->shots);
    out->clips = calloc(count, sizeof *out->clips);
    ok = ok && cands != NULL && weights != NULL && lens != NULL && out->shots != NULL && out->clips != NULL &&
         footage_init(&fo, song, an);
    size_t last = count; /* no clip yet */
    const float *prev_thumb = NULL;
    for (size_t k = 0; ok && k + 1 < an; k++) {
        long f0 = all[k].frame;
        long nf = all[k + 1].frame - f0;
        double x = all[k].x;
        if (nf <= 0) {
            continue;
        }
        double need = (double)nf / o->fps;
        bool hook = (double)f0 < o->hook * o->fps;
        size_t n = 0;
        if (x >= 0.0 && cr_rng_unit(&rng) < o->p_sync) {
            double frac = x - floor(x);
            double delta = time_at(grid, gn, x) - (double)f0 / o->fps; /* the beat's place in the shot */
            n = synced_candidates(&fo, last, grid[(size_t)x].bp, frac, delta, need, o->trim, cands, ccap);
            for (size_t i = 0; n > 40 && i < 40; i++) { /* a random 40 of them */
                size_t j = i + cr_rng_index(&rng, n - i);
                struct cand t = cands[i];
                cands[i] = cands[j];
                cands[j] = t;
            }
            n = n > 40 ? 40 : n;
        }
        if (n == 0) {
            /* any footage: clips long enough, least used first, at a random place */
            bool any = false;
            for (size_t c = 0; c < count; c++) {
                double usable = clips[c].duration - 2.0 * o->trim;
                weights[c] = c != last && usable >= need ? usable / pow(1.0 + fo.usage[c], 2.0) : 0.0;
                any = any || weights[c] > 0.0;
            }
            for (size_t c = 0; !any && c < count; c++) {
                double usable = clips[c].duration - 2.0 * o->trim;
                weights[c] = usable / pow(1.0 + fo.usage[c], 2.0);
            }
            for (size_t i = 0; i < 24; i++) {
                size_t c = cr_rng_weighted(&rng, weights, count);
                double hi = fmax(o->trim, clips[c].duration - o->trim - need);
                cands[n].clip = c;
                cands[n].start = cr_rng_range(&rng, o->trim, hi > o->trim ? hi : o->trim + 1e-9);
                cands[n].sync = false;
                n++;
            }
        }
        for (size_t i = 0; i < n; i++) {
            size_t c = cands[i].clip;
            double cneed = need * (cands[i].sync ? fo.speed[c] : 1.0);
            double sc = score(&fo, c, cands[i].start, cneed, prev_thumb, &cands[i].thumb);
            double overlap = 0.0;
            for (size_t u = 0; u < fo.used_n[c]; u++) {
                double a = fmax(cands[i].start, fo.used[c][u].a);
                double b = fmin(cands[i].start + cneed, fo.used[c][u].b);
                overlap += b > a ? b - a : 0.0;
            }
            sc *= 1.0 / (1.0 + 3.0 * overlap / need);
            sc *= 1.0 / pow(1.0 + fo.usage[c], 1.5);
            if (hook) {
                sc = sc * sc * sc; /* the opening: strongest shots only */
            }
            cands[i].sc = sc;
            weights[i] = pow(fmax(1e-6, sc), 2.0);
        }
        const struct cand *pick = &cands[cr_rng_weighted(&rng, weights, n)];
        double speed = pick->sync ? round(fo.speed[pick->clip] * 100000.0) / 100000.0 : 1.0;
        double usable = clips[pick->clip].duration - 2.0 * o->trim;
        fo.used[pick->clip][fo.used_n[pick->clip]].a = pick->start;
        fo.used[pick->clip][fo.used_n[pick->clip]].b = pick->start + need * speed;
        fo.used_n[pick->clip]++;
        fo.usage[pick->clip] += need * speed / (usable > 0.0 ? usable : 1.0);
        struct cr_shot *s = &out->shots[out->count];
        s->clip = pick->clip;
        s->start = round(pick->start * 1000.0) / 1000.0;
        s->frames = nf;
        s->at = f0;
        s->sync = pick->sync;
        s->speed = speed;
        lens[out->count] = need;
        out->count++;
        stats->synced_shots += pick->sync ? 1U : 0U;
        last = pick->clip;
        prev_thumb = pick->thumb;
    }
    if (ok && out->count > 0) {
        out->seed = o->seed;
        out->fps = o->fps;
        (void)snprintf(out->song, sizeof out->song, "%s", song->path);
        out->total_frames = all[an - 1].frame;
        out->clip_count = count;
        for (size_t c = 0; c < count; c++) {
            memcpy(out->clips[c], clips[c].path, CR_PATH);
            stats->synced_clips += fo.speed[c] > 0.0 ? 1U : 0U;
        }
        stats->shortest = cr_percentile(lens, out->count, 0.0);
        stats->median = cr_median(lens, out->count);
        stats->longest = cr_percentile(lens, out->count, 100.0);
    } else {
        ok = ok && CR_FAIL(err, "the plan came out empty");
        if (err[0] == '\0') {
            (void)CR_FAIL(err, "out of memory");
        }
    }
    footage_free(&fo);
    free(grid);
    free(all);
    free(cands);
    free(weights);
    free(lens);
    if (!ok) {
        cr_plan_free(out);
    }
    return ok;
}

bool cr_plan_save(const struct cr_plan *plan, const char *json_path, char err[CR_ERR])
{
    json_t *shots = json_array();
    for (size_t i = 0; shots != NULL && i < plan->count; i++) {
        const struct cr_shot *s = &plan->shots[i];
        (void)json_array_append_new(shots, json_pack("{s:s, s:f, s:I, s:I, s:b, s:f}", "clip", plan->clips[s->clip],
                                                     "start", s->start, "frames", (json_int_t)s->frames, "at",
                                                     (json_int_t)s->at, "sync", s->sync ? 1 : 0, "speed", s->speed));
    }
    json_t *root = json_pack("{s:I, s:i, s:s, s:I, s:o}", "seed", (json_int_t)plan->seed, "fps", plan->fps, "song",
                             plan->song, "total_frames", (json_int_t)plan->total_frames, "shots", shots);
    char *text = root != NULL ? json_dumps(root, JSON_INDENT(0) | JSON_REAL_PRECISION(9)) : NULL;
    json_decref(root);
    if (text == NULL) {
        return CR_FAIL(err, "out of memory");
    }
    bool ok = cr_write_file(json_path, text, strlen(text), err);
    free(text);
    return ok;
}

bool cr_plan_load(const char *json_path, struct cr_plan *out, char err[CR_ERR])
{
    memset(out, 0, sizeof *out);
    json_error_t je;
    json_t *root = json_load_file(json_path, 0, &je);
    const json_t *shots = json_object_get(root, "shots");
    const char *song = json_string_value(json_object_get(root, "song"));
    size_t n = json_array_size(shots);
    if (!json_is_object(root) || n == 0 || song == NULL) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: %s", json_path, root == NULL ? je.text : "not an edit plan");
    }
    out->shots = calloc(n, sizeof *out->shots);
    out->clips = calloc(n, sizeof *out->clips); /* at most one new path per shot */
    bool ok = out->shots != NULL && out->clips != NULL;
    for (size_t i = 0; ok && i < n; i++) {
        const json_t *s = json_array_get(shots, i);
        const char *clip = json_string_value(json_object_get(s, "clip"));
        const json_t *speed = json_object_get(s, "speed");
        if (clip == NULL || strlen(clip) >= CR_PATH) {
            ok = false;
            break;
        }
        size_t c = 0;
        while (c < out->clip_count && strcmp(out->clips[c], clip) != 0) {
            c++;
        }
        if (c == out->clip_count) {
            (void)snprintf(out->clips[c], CR_PATH, "%s", clip);
            out->clip_count++;
        }
        out->shots[i].clip = c;
        out->shots[i].start = json_number_value(json_object_get(s, "start"));
        out->shots[i].frames = (long)json_integer_value(json_object_get(s, "frames"));
        out->shots[i].at = (long)json_integer_value(json_object_get(s, "at"));
        out->shots[i].sync = json_is_true(json_object_get(s, "sync"));
        out->shots[i].speed = json_is_number(speed) ? json_number_value(speed) : 1.0;
        ok = out->shots[i].frames > 0 && out->shots[i].speed > 0.0;
    }
    out->count = n;
    out->seed = (uint64_t)json_integer_value(json_object_get(root, "seed"));
    out->fps = (int)json_integer_value(json_object_get(root, "fps"));
    out->total_frames = (long)json_integer_value(json_object_get(root, "total_frames"));
    (void)snprintf(out->song, sizeof out->song, "%s", song);
    json_decref(root);
    if (!ok || out->fps <= 0) {
        cr_plan_free(out);
        return CR_FAIL(err, "%.300s: not an edit plan", json_path);
    }
    return true;
}

void cr_plan_free(struct cr_plan *plan)
{
    free(plan->shots);
    free(plan->clips);
    memset(plan, 0, sizeof *plan);
}
