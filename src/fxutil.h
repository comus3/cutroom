/* fxutil: what the footage, effect and output tools share: running ffmpeg politely, small probes,
 * command splitting, a process pool that keeps each job's error output, directory listings, and
 * the plans of the stream-rot effect (pure functions of a seed). */
#ifndef CR_FXUTIL_H
#define CR_FXUTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "curve.h"
#include "proc.h"
#include "util.h"

/* Prints "error: ..." on stderr and returns 1 (the exit status of a failed tool). */
__attribute__((format(printf, 1, 2))) int fx_error(const char *fmt, ...);

/* Starts an ffmpeg command line: nice -n 10 ffmpeg -nostdin -v error. */
void fx_ffmpeg_argv(struct cr_argv *a);
/* true when this ffmpeg has the filter (drawtext needs a build with libfreetype). */
bool fx_filter_exists(const char *name);
/* The first line ffprobe prints for the first video stream's entries ("stream=color_transfer",
 * "stream_tags=comment"), trimmed; false when ffprobe failed. */
bool fx_probe_video(const char *path, const char *entries, char out[64]);
/* The video frame rate as ffprobe writes it ("30000/1001") and as a number. */
bool fx_probe_rate(const char *path, char text[64], double *fps);

/* "dir/clip.mp4" -> "dir/clip.part.mp4": where a result is written before it is renamed. */
bool fx_part_name(const char *out, char part[CR_PATH]);
/* The file name's extension (without the dot) is one of the comma list, ignoring case. */
bool fx_ext_in(const char *name, const char *list);
bool fx_is_dir(const char *path);

/* Splits a command line into arguments on spaces: 'single' and "double" quotes group (inside
 * double quotes a backslash escapes " and \), a backslash outside quotes escapes one character.
 * No shell is involved. */
bool fx_split_cmd(const char *cmd, struct cr_argv *out, char err[CR_ERR]);

/* Names (not paths) of the regular files in a directory whose extension is in the comma list
 * (NULL = any), sorted. The array is one allocation, free it with free(). */
struct fx_names {
    char (*name)[256];
    size_t count;
};
bool fx_list_dir(const char *dir, const char *exts, struct fx_names *out, char err[CR_ERR]);

/* Like cr_run_pool, but each command's standard error goes to the file logs[i]. */
size_t fx_pool(struct cr_argv *cmds, const char *const *logs, size_t count, size_t jobs,
               void (*done)(void *ctx, size_t i, bool ok), void *ctx);

/* The last `max` bytes of a text file (to be freed; "" when unreadable). */
char *fx_tail_of(const char *path, size_t max);

/* Test hook of the ingest tool: called with the partial copy's path after the copy and before
 * the comparison. NULL in normal use. */
extern void (*fx_ingest_hook)(const char *part_path);

/* ---- stream rot: the plans (all drawn from one cr_rng, so one seed gives one result) ---- */

struct fx_rot_plan {
    size_t frames;   /* frames of the bad stream */
    float *mult;     /* bit budget of each frame: 1 = untouched */
    size_t dips;
    char *zones;     /* x264 zones string for the budget, "" when none is below 1 */
    double *keys;    /* irregular keyframe times (s from the start of the bad stream) */
    size_t key_count;
};

/* level: the worst-ness 0..1 over seconds from the start of the bad stream. starve_from: seconds
 * from that start after which the stream is starved all the time (negative = never). */
bool fx_rot_plan_make(struct cr_rng *rng, const struct cr_curve *level, double starve_from, double fps,
                      size_t frames, struct fx_rot_plan *plan);
void fx_rot_plan_free(struct fx_rot_plan *plan);
/* The keyframe times as ffmpeg's -force_key_frames wants them (to be freed). */
char *fx_rot_keys_text(const struct fx_rot_plan *plan);
/* Maybe flips a few bytes inside one motion VOP (the bytes are changed in place). Returns how
 * many were flipped, 0 when this VOP is left alone. */
size_t fx_rot_damage(struct cr_rng *rng, uint8_t *vop, size_t len, int type, double level, bool starved);

#endif
