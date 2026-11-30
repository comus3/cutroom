/* cutroom beat: the beat grid of a song. */
#include <stdio.h>

#include "beat.h"
#include "tools.h"

static int run(const struct cr_args *args)
{
    static struct cr_song song;
    char err[CR_ERR] = "";
    const char *out = cr_arg(args, "out");
    if (!cr_song_analyze(cr_arg(args, "song"), cr_arg_num(args, "bpm-min"), cr_arg_num(args, "bpm-max"), &song,
                         err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    if (!cr_song_save(&song, out, err)) {
        (void)fprintf(stderr, "error: %s\n", err);
        cr_song_free(&song);
        return 1;
    }
    (void)printf("%.3f bpm (period %.3f ms), first beat at %.3f s, %zu beats over %.1f s\n", song.bpm,
                 song.period * 1000.0, song.phase, song.count, song.duration);
    (void)printf("on-beat / off-beat onset ratio %.2f%s, bars start on beat %d, 16-beat phrases on beat %d\n",
                 song.contrast, song.contrast < 1.1 ? " (weak: check the grid by ear)" : "", song.bar_phase,
                 song.phrase16);
    if (cr_arg_flag(args, "blocks")) {
        (void)printf("8-beat blocks (start: low / full energy):\n");
        for (size_t i = (size_t)(song.phrase16 % 8); i + 8 <= song.count; i += 8) {
            double low = 0.0;
            double full = 0.0;
            for (size_t k = 0; k < 8; k++) {
                low += song.low[i + k] / 8.0;
                full += song.full[i + k] / 8.0;
            }
            char bar[31];
            int fill = (int)(low * 30.0);
            for (int k = 0; k < 30; k++) {
                bar[k] = k < fill ? '#' : ' ';
            }
            bar[30] = '\0';
            (void)printf("%2d:%05.2f  beat %4zu  low %.2f %s full %.2f\n", (int)(song.beats[i] / 60.0),
                         song.beats[i] - 60.0 * (int)(song.beats[i] / 60.0), i, low, bar, full);
        }
    }
    (void)printf("done %s\n", out);
    cr_song_free(&song);
    return 0;
}

static const struct cr_param params[] = {
    {"song", CR_K_FILE_IN, true, true, NULL, NULL, "the music file (anything ffmpeg reads)"},
    {"out", CR_K_FILE_OUT, false, false, "song.json", NULL, "where the grid is written"},
    {"bpm-min", CR_K_FLOAT, false, false, "70", NULL, "slowest tempo considered"},
    {"bpm-max", CR_K_FLOAT, false, false, "190", NULL, "fastest tempo considered"},
    {"blocks", CR_K_FLAG, false, false, NULL, NULL, "also print the energy of every 8-beat block (to find drops)"},
};

const struct cr_tool cr_tool_beat = {
    .name = "beat",
    .group = "Music",
    .summary = "Fit a constant beat grid to a song: tempo, beat times, bars, energy per beat",
    .details = "For music with one steady tempo. The period comes from the song's repetition at a lag of 8\n"
               "beats and is corrected until the grid does not drift over the song; the phase is where the\n"
               "grid collects the most onsets. The result is a JSON file the other tools read.",
    .params = params,
    .param_count = sizeof params / sizeof params[0],
    .mem_cap = NULL,
    .run = run,
};
