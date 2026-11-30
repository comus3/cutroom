/* clipinfo: what the editor knows about one clip, measured once and cached.
 *
 * Picture (10 samples a second from a 160x90 decode):
 *   bright  mean luma 0..1          motion  mean absolute difference to the previous sample
 *   sharp   variance of the Laplacian   color  mean RGB        thumb  9x16 grey tiles
 *
 * Sound sync: the clip's sound is matched against reference songs (the versions that may have
 * been playing while filming). Where one is clearly audible, its beat grid is known in clip
 * time: beats = (clip time, bar position), bar position 0 = first beat of a bar. An editor can
 * then start a shot on a clip beat with the same bar position as the output beat, so the moves
 * land on the beats. */
#ifndef CR_CLIPINFO_H
#define CR_CLIPINFO_H

#include <stdbool.h>
#include <stddef.h>

#include "beat.h"
#include "util.h"

#define CR_CLIP_RATE 10 /* picture samples per second */
#define CR_THUMB 144    /* 9 rows x 16 columns */

struct cr_clip_beat {
    double t;
    int bar_pos;
};

struct cr_clipinfo {
    size_t n; /* picture samples */
    float *bright;
    float *motion;
    float *sharp;
    float *color; /* n x 3 */
    float *thumb; /* n x CR_THUMB */
    /* sync */
    char ref[CR_PATH]; /* the song heard in the clip, "" = none */
    struct cr_clip_beat *beats;
    size_t beat_count;
    double share;      /* part of the clip's 8 s windows that agree on the song's beat */
    double ibi;        /* the reference song's beat period */
    double profile[2]; /* beat-pattern match on the beat and half a beat off */
};

/* A reference song ready for matching. */
struct cr_ref;
struct cr_ref *cr_ref_open(const char *song_path, const char *cache_dir, char err[CR_ERR]);
void cr_ref_close(struct cr_ref *ref);

/* Measures a clip (or reads the cache under cache_dir). refs may be empty: no sync is looked for. */
bool cr_clipinfo_get(const char *clip, const char *cache_dir, struct cr_ref *const *refs, size_t ref_count,
                     struct cr_clipinfo *out, char err[CR_ERR]);
void cr_clipinfo_free(struct cr_clipinfo *info);

/* The pure parts, for the tests. */

/* Picture measures of one more grey frame (w x h, 0..255) given the previous one (NULL = first). */
void cr_frame_measures(const unsigned char *grey, const unsigned char *prev, int w, int h, float *bright,
                       float *motion, float *sharp, float thumb[CR_THUMB]);

struct cr_window {
    double t0, t1;  /* in the clip */
    double offset;  /* song time = clip time + offset (modulo the song's duration) */
    double score;
};

/* Keeps the windows that agree with the majority on the beat phase and turns them into beats in
 * clip time. Returns the beats (to be freed) and the share of agreeing windows. */
struct cr_clip_beat *cr_sync_beats(const struct cr_window *windows, size_t count, const struct cr_song *song,
                                   double clip_duration, size_t *beat_count, double *share);

#endif
