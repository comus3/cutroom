/* project: the files a project directory holds and the tools share.
 *
 *   song.json    the beat grid of the edit's song            (cutroom beat)
 *   refs.json    ["song a.mp3", ...] songs that may be heard in the footage (written by hand)
 *   clips.json   [{"path", "size", "duration"}, ...]         (cutroom scan)
 *   plan.json    the edit                                    (cutroom plan)
 *   build/       caches (clip measurements, rendered shots)  out/  results
 */
#ifndef CR_PROJECT_H
#define CR_PROJECT_H

#include <stdbool.h>
#include <stddef.h>

#include "clipinfo.h"
#include "util.h"

struct cr_clip {
    char path[CR_PATH];
    long long size;
    double duration;
};

struct cr_clips {
    struct cr_clip *v;
    size_t n;
};

/* A missing file is an empty list (true); a damaged one is an error. */
bool cr_clips_load(const char *json_path, struct cr_clips *out, char err[CR_ERR]);
bool cr_clips_save(const char *json_path, const struct cr_clips *clips, char err[CR_ERR]);
bool cr_clips_add(struct cr_clips *clips, const struct cr_clip *clip);
const struct cr_clip *cr_clips_find(const struct cr_clips *clips, const char *path);
void cr_clips_free(struct cr_clips *clips);

struct cr_refs {
    struct cr_ref **v;
    size_t n;
};

/* Opens every song of a refs.json (NULL or a missing file: no references, true). */
bool cr_refs_open(const char *refs_json, const char *cache_dir, struct cr_refs *out, char err[CR_ERR]);
void cr_refs_close(struct cr_refs *refs);

#endif
