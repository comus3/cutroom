/* beat: the beat grid of a song. Electronic music keeps one tempo, so the grid is one period and
 * one phase fitted over the whole song (a beat tracker that follows the music beat by beat
 * drifts by a few bpm on such material). */
#ifndef CR_BEAT_H
#define CR_BEAT_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

struct cr_song {
    char path[CR_PATH];
    double duration;
    double bpm;
    double period; /* seconds between two beats */
    double phase;  /* time of the first beat */
    size_t count;  /* beats */
    double *beats; /* times */
    double *energy; /* per beat, 0..1: loudness */
    double *punch;  /* per beat, 0..1: strongest onset in the beat */
    double *low;    /* per beat, 0..1: energy under 150 Hz */
    double *full;   /* per beat, 0..1: energy of the whole spectrum */
    bool *downbeat; /* first beat of a bar (4 beats) */
    int bar_phase;  /* index of the first downbeat, 0..3 */
    int phrase16;   /* offset in beats of the 16-beat phrases, 0..15 */
    double contrast; /* on-beat / off-beat onset ratio: how sure the grid is (1 = not at all) */
};

/* What the fit needs from the sound, so it can be tested on synthetic envelopes. */
struct cr_grid {
    double period;
    double phase;
    double contrast;
};

/* Fits period and phase to an onset envelope (fps frames per second). bpm_lo..bpm_hi bounds the
 * first tempo guess. false when the envelope is too short or silent. */
bool cr_fit_grid(const double *onset, size_t frames, double fps, double duration, double bpm_lo, double bpm_hi,
                 struct cr_grid *out);

/* Decodes and analyses a song. */
bool cr_song_analyze(const char *path, double bpm_lo, double bpm_hi, struct cr_song *out, char err[CR_ERR]);
bool cr_song_save(const struct cr_song *s, const char *json_path, char err[CR_ERR]);
bool cr_song_load(const char *json_path, struct cr_song *out, char err[CR_ERR]);
void cr_song_free(struct cr_song *s);

#endif
