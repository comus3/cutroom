/* plan: the beat-synced fast-cut editor. Pure: the same seed and inputs give the same edit.
 *
 * Cuts fall on the beats of the (looping) song: shot lengths in beats drawn by the music's
 * energy, half-beat stutters and long holds on bar starts, flash cuts on punchy beats. Each shot
 * prefers footage in which the same song is heard (started on a clip beat with the same bar
 * position and sped up or down to the song's tempo, so moves stay locked for the whole shot);
 * candidates are scored on motion, sharpness, contrast with the previous shot and reuse. */
#ifndef CR_PLAN_H
#define CR_PLAN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "beat.h"
#include "clipinfo.h"
#include "project.h"
#include "util.h"

struct cr_shot {
    size_t clip;   /* index in the clip list the plan was made from */
    double start;  /* seconds into the clip */
    long frames;   /* output frames */
    long at;       /* output frame the shot starts on */
    bool sync;     /* beat-synced footage */
    double speed;  /* playback speed (1 = as shot) */
};

struct cr_plan {
    uint64_t seed;
    int fps;
    char song[CR_PATH];
    long total_frames;
    struct cr_shot *shots;
    size_t count;
    char (*clips)[CR_PATH]; /* the paths the shots' indices mean */
    size_t clip_count;
};

struct cr_plan_opts {
    uint64_t seed;
    int fps;
    double length;     /* seconds of video */
    double trim;       /* seconds ignored at both ends of every clip */
    double p_stutter;  /* chance of a half-beat stutter */
    double p_hold;     /* chance of a long hold on a bar start */
    double p_sync;     /* chance a shot uses beat-synced footage when there is some */
    double p_flash;    /* chance a shot opens with a 2-5 frame flash of another clip */
    double hook;       /* the first seconds take only the strongest shots */
};

#define CR_PLAN_DEFAULTS ((struct cr_plan_opts){0, 50, 3600.0, 2.0, 0.06, 0.05, 0.7, 0.07, 15.0})

struct cr_plan_stats {
    size_t synced_clips;
    size_t synced_shots;
    double shortest, median, longest; /* shot lengths, seconds */
};

/* clips and info run in parallel (count entries); every clip must be longer than 2 trim. */
bool cr_plan_make(const struct cr_song *song, const struct cr_clip *clips, const struct cr_clipinfo *info,
                  size_t count, const struct cr_plan_opts *opts, struct cr_plan *out, struct cr_plan_stats *stats,
                  char err[CR_ERR]);
bool cr_plan_save(const struct cr_plan *plan, const char *json_path, char err[CR_ERR]);
bool cr_plan_load(const char *json_path, struct cr_plan *out, char err[CR_ERR]);
void cr_plan_free(struct cr_plan *plan);

#endif
