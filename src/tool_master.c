/* cutroom master: the delivery file. */
#include <jansson.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fxutil.h"
#include "tools.h"

static double number_of(const json_t *v)
{
    if (json_is_string(v)) {
        return strtod(json_string_value(v), NULL);
    }
    return json_is_number(v) ? json_number_value(v) : 0.0;
}

static double rate_of(const char *text)
{
    char *end = NULL;
    double a = strtod(text, &end);
    double b = end != NULL && *end == '/' ? strtod(end + 1, NULL) : 1.0;
    return b > 0.0 ? a / b : 0.0;
}

/* What ffprobe says about the finished file. */
static bool report(const char *path)
{
    struct cr_argv a;
    char *text = NULL;
    char err[CR_ERR];
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffprobe", "-v", "error", "-select_streams", "v:0", "-show_entries",
                 "stream=width,height,r_frame_rate,bit_rate:format=duration,size,bit_rate", "-of", "json", path,
                 (char *)NULL);
    bool ok = cr_run(&a, &text, NULL, true, err);
    cr_argv_free(&a);
    if (!ok) {
        free(text);
        return false;
    }
    json_t *root = json_loads(text, 0, NULL);
    free(text);
    if (!json_is_object(root)) {
        json_decref(root);
        return false;
    }
    json_t *fmt = json_object_get(root, "format");
    json_t *s = json_array_get(json_object_get(root, "streams"), 0);
    const char *rate = json_string_value(json_object_get(s, "r_frame_rate"));
    (void)printf("size        %.1f MB\n", number_of(json_object_get(fmt, "size")) / 1e6);
    (void)printf("picture     %.0fx%.0f at %.3f fps\n", number_of(json_object_get(s, "width")),
                 number_of(json_object_get(s, "height")), rate != NULL ? rate_of(rate) : 0.0);
    (void)printf("bit rate    %.0f kb/s video, %.0f kb/s in all\n", number_of(json_object_get(s, "bit_rate")) / 1e3,
                 number_of(json_object_get(fmt, "bit_rate")) / 1e3);
    double d = number_of(json_object_get(fmt, "duration"));
    (void)printf("duration    %d:%05.2f (%.2f s)\n", (int)(d / 60.0), d - 60.0 * (int)(d / 60.0), d);
    json_decref(root);
    return true;
}

static int run(const struct cr_args *args)
{
    char in[CR_PATH];
    char out[CR_PATH];
    char part[CR_PATH];
    char audio[CR_PATH];
    long height = cr_arg_int(args, "height");
    long crf = cr_arg_int(args, "crf");
    cr_expand(cr_arg(args, "in"), in);
    cr_expand(cr_arg(args, "out"), out);
    if (height < 16 || crf < 0 || crf > 51) {
        return fx_error("height must be at least 16 and crf 0..51");
    }
    if (!fx_part_name(out, part)) {
        return fx_error("path too long");
    }
    struct cr_argv a;
    char err[CR_ERR] = "";
    char vf[160];
    (void)snprintf(vf, sizeof vf, "scale=-2:%ld:flags=lanczos+accurate_rnd+full_chroma_int", height);
    cr_argv_init(&a);
    fx_ffmpeg_argv(&a);
    cr_argv_adds(&a, "-y", "-i", in, (char *)NULL);
    if (cr_arg_given(args, "audio")) {
        cr_expand(cr_arg(args, "audio"), audio);
        cr_argv_adds(&a, "-i", audio, "-map", "0:v:0", "-map", "1:a:0", (char *)NULL);
    } else {
        cr_argv_adds(&a, "-map", "0:v:0", "-map", "0:a?", (char *)NULL);
    }
    cr_argv_adds(&a, "-vf", vf, "-c:v", "libx264", "-preset", cr_arg(args, "preset"), "-crf", (char *)NULL);
    cr_argv_addf(&a, "%ld", crf);
    cr_argv_adds(&a, "-pix_fmt", "yuv420p", "-profile:v", "high", "-c:a", "aac", "-b:a", "320k", "-shortest",
                 "-movflags", "+faststart", part, (char *)NULL);
    (void)printf("encoding %s at %ld p, crf %ld, preset %s\n", cr_basename(in), height, crf, cr_arg(args, "preset"));
    (void)fflush(stdout);
    bool ok = cr_run(&a, NULL, NULL, false, err);
    cr_argv_free(&a);
    if (!ok) {
        (void)unlink(part);
        return fx_error("ffmpeg failed (%s)", err);
    }
    if (rename(part, out) != 0) {
        (void)unlink(part);
        return fx_error("cannot write %.300s", out);
    }
    if (!report(out)) {
        return fx_error("ffprobe could not read the result %.300s", out);
    }
    (void)printf("done %s\n", out);
    return 0;
}

static const struct cr_param params[] = {
    {"in", CR_K_FILE_IN, true, true, NULL, NULL, "the finished picture (a render)"},
    {"out", CR_K_FILE_OUT, true, true, NULL, NULL, "the delivery file (.mp4)"},
    {"height", CR_K_INT, false, false, "1080", NULL, "picture height; the width follows the aspect ratio"},
    {"audio", CR_K_FILE_IN, false, false, NULL, NULL, "the sound to put under it (default: the sound of IN)"},
    {"crf", CR_K_INT, false, false, "14", NULL, "x264 quality (lower is better)"},
    {"preset", CR_K_CHOICE, false, false, "slow", "ultrafast|superfast|veryfast|faster|fast|medium|slow|slower|veryslow",
     "x264 speed against size"},
};

const struct cr_tool cr_tool_master = {
    .name = "master",
    .group = "Output",
    .summary = "Make the delivery file: scaled, H.264 high profile, AAC 320k, faststart",
    .details = "Lanczos scaling with accurate rounding, yuv420p, x264 high profile, AAC at 320 kb/s,\n"
               "the moov atom at the front. It prints what ffprobe says about the result.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
