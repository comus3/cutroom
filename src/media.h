/* media: asking ffprobe and ffmpeg for facts, sound and pictures. */
#ifndef CR_MEDIA_H
#define CR_MEDIA_H

#include <stdbool.h>
#include <stddef.h>

#include "util.h"

struct cr_probe {
    double duration; /* seconds */
    long duration_ms;  /* the same, as the whole number the container text gives (for sizing) */
    int width, height; /* 0 without a video stream */
    double fps;        /* 0 without a video stream */
    long frames;       /* 0 when the container does not say */
    bool has_audio;
};

bool cr_probe(const char *path, struct cr_probe *out, char err[CR_ERR]);

/* The whole sound of a file as mono float samples at the given rate (to be freed). */
float *cr_decode_audio(const char *path, int rate, size_t *count, char err[CR_ERR]);

/* Small frames of a video at a fixed rate: packed bytes, `channels` per pixel (1 = grey,
 * 3 = RGB), frame after frame (to be freed). */
unsigned char *cr_decode_frames(const char *path, double fps, int width, int height, int channels,
                                size_t *frame_count, char err[CR_ERR]);

#endif
