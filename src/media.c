#include "media.h"

#include <jansson.h>
#include <stdlib.h>
#include <string.h>

#include "proc.h"

static double fraction(const char *text)
{
    if (text == NULL) {
        return 0.0;
    }
    char *end = NULL;
    double a = strtod(text, &end);
    if (end != NULL && *end == '/') {
        double b = strtod(end + 1, NULL);
        return b > 0.0 ? a / b : 0.0;
    }
    return a;
}

static double number_of(const json_t *v)
{
    if (json_is_string(v)) {
        return strtod(json_string_value(v), NULL);
    }
    return json_is_number(v) ? json_number_value(v) : 0.0;
}

/* "143.52" -> 143520, by digits (sizes of buffers are derived from this, never from a float). */
static long milliseconds(const char *text)
{
    long ms = 0;
    int decimals = -1;
    for (const char *p = text; p != NULL && *p != '\0' && ms < 4000000000L; p++) {
        if (*p == '.' && decimals < 0) {
            decimals = 0;
        } else if (*p >= '0' && *p <= '9' && decimals < 3) {
            ms = ms * 10 + (*p - '0');
            decimals += decimals >= 0 ? 1 : 0;
        } else if (*p < '0' || *p > '9') {
            break;
        }
    }
    for (int d = decimals < 0 ? 0 : decimals; d < 3; d++) {
        ms *= 10;
    }
    return ms;
}

bool cr_probe(const char *path, struct cr_probe *out, char err[CR_ERR])
{
    struct cr_argv a;
    char *text = NULL;
    memset(out, 0, sizeof *out);
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffprobe", "-v", "error", "-show_entries",
                 "format=duration:stream=codec_type,width,height,avg_frame_rate,nb_frames", "-of", "json", path,
                 (char *)NULL);
    bool ok = cr_run(&a, &text, NULL, true, err);
    cr_argv_free(&a);
    if (!ok) {
        free(text);
        return CR_FAIL(err, "%.300s: not a media file ffprobe can read", path);
    }
    json_t *root = json_loads(text, 0, NULL);
    free(text);
    if (!json_is_object(root)) {
        json_decref(root);
        return CR_FAIL(err, "%.300s: ffprobe gave no answer", path);
    }
    const json_t *duration = json_object_get(json_object_get(root, "format"), "duration");
    out->duration = number_of(duration);
    out->duration_ms = milliseconds(json_string_value(duration));
    size_t i;
    json_t *s;
    json_array_foreach(json_object_get(root, "streams"), i, s)
    {
        const char *type = json_string_value(json_object_get(s, "codec_type"));
        if (type != NULL && strcmp(type, "video") == 0 && out->width == 0) {
            out->width = (int)json_integer_value(json_object_get(s, "width"));
            out->height = (int)json_integer_value(json_object_get(s, "height"));
            out->fps = fraction(json_string_value(json_object_get(s, "avg_frame_rate")));
            out->frames = (long)number_of(json_object_get(s, "nb_frames"));
        } else if (type != NULL && strcmp(type, "audio") == 0) {
            out->has_audio = true;
        }
    }
    json_decref(root);
    return true;
}

float *cr_decode_audio(const char *path, int rate, size_t *count, char err[CR_ERR])
{
    struct cr_argv a;
    char *raw = NULL;
    size_t len = 0;
    cr_argv_init(&a);
    cr_argv_adds(&a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", "-i", path, "-vn", "-ac", "1",
                 "-ar", (char *)NULL);
    cr_argv_addf(&a, "%d", rate);
    cr_argv_adds(&a, "-f", "f32le", "-", (char *)NULL);
    bool ok = cr_run(&a, &raw, &len, true, err);
    cr_argv_free(&a);
    if (!ok || len < sizeof(float)) {
        free(raw);
        (void)CR_FAIL(err, "%.300s: no sound could be decoded", path);
        return NULL;
    }
    *count = len / sizeof(float);
    /* the buffer came from malloc: aligned for anything */
    return (float *)(void *)raw;
}

unsigned char *cr_decode_frames(const char *path, double fps, int width, int height, int channels,
                                size_t *frame_count, char err[CR_ERR])
{
    struct cr_argv a;
    char *raw = NULL;
    size_t len = 0;
    cr_argv_init(&a);
    cr_argv_adds(&a, "nice", "-n", "10", "ffmpeg", "-nostdin", "-v", "error", "-threads", "4", "-i", path, "-an",
                 "-vf", (char *)NULL);
    cr_argv_addf(&a, "fps=%g,scale=%d:%d:flags=area", fps, width, height);
    cr_argv_adds(&a, "-pix_fmt", channels == 1 ? "gray" : "rgb24", "-f", "rawvideo", "-", (char *)NULL);
    bool ok = cr_run(&a, &raw, &len, true, err);
    cr_argv_free(&a);
    size_t frame = (size_t)width * (size_t)height * (size_t)channels;
    if (!ok || len < frame) {
        free(raw);
        (void)CR_FAIL(err, "%.300s: no picture could be decoded", path);
        return NULL;
    }
    *frame_count = len / frame;
    return (unsigned char *)raw;
}
