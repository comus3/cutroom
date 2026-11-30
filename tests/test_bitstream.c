/* test_bitstream: MPEG-4 elementary streams, on hand-made bytes and on a stream ffmpeg made. */
#include <ftw.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bitstream.h"
#include "check.h"
#include "proc.h"
#include "util.h"

#define V(type_bits, ...) 0x00, 0x00, 0x01, 0xB6, (uint8_t)((type_bits) << 6), __VA_ARGS__

static void test_hand_made(void)
{
    static const uint8_t s[] = {
        0x00, 0x00, 0x01, 0xB0, 0x01,       /* visual object sequence header */
        0x00, 0x00, 0x01, 0xB5, 0x09,       /* visual object */
        V(0, 0xAA, 0xBB),                   /* I, 7 bytes */
        V(1, 0xCC, 0xDD, 0xEE),             /* P, 8 bytes */
        0x00, 0x00, 0x01, 0xB3, 0x77,       /* a group header at the tail of the P chunk */
        V(1, 0x11),                         /* P, 6 bytes */
        0x00, 0x00, 0x01, 0x20, 0x01,       /* a layer header at the tail */
        V(2, 0x22, 0x33),                   /* B */
    };
    struct cr_m4v m;
    CHECK(cr_m4v_split(s, sizeof s, &m));
    CHECK(m.count == 4 && m.head == 10);
    CHECK(m.vop[0].type == CR_VOP_I && m.vop[1].type == CR_VOP_P && m.vop[2].type == CR_VOP_P &&
          m.vop[3].type == CR_VOP_B);
    CHECK(m.vop[0].off == 10 && m.vop[0].len == 7);
    CHECK(m.vop[1].len == 8); /* the B3 tail is cut off */
    CHECK(m.vop[2].len == 6); /* the 20 tail is cut off */
    CHECK(m.vop[3].len == 7);
    CHECK(m.vop[1].off == 17 && m.vop[2].off == 30);

    /* the plan: motion VOPs are 1, 2, 3 (index into vop); bloom repeats the first one twice more */
    struct cr_bloom bl[] = {{0, 1}, {0, 2}};
    size_t pick[8] = {0};
    CHECK(cr_m4v_motion_plan(&m, bl, 2, 5, pick) == 3);
    CHECK(pick[0] == 1 && pick[1] == 1 && pick[2] == 1 && pick[3] == 2 && pick[4] == 3); /* last entry wins: +2 */
    CHECK(cr_m4v_motion_plan(&m, NULL, 0, 6, pick) == 3);
    CHECK(pick[0] == 1 && pick[1] == 2 && pick[2] == 3 && pick[3] == 3 && pick[5] == 3); /* padded with the last */
    CHECK(cr_m4v_motion_plan(&m, bl, 2, 2, pick) == 3 && pick[0] == 1 && pick[1] == 1); /* cut to n */

    /* splice: header of a, all of a, then the picks of b */
    size_t pk[] = {1, 1, 2};
    size_t len = 0;
    uint8_t *sp = cr_m4v_splice(&m, &m, pk, 3, &len);
    CHECK(sp != NULL && len == 10 + 7 + 8 + 6 + 7 + 8 + 8 + 6);
    if (sp != NULL && len == 10 + 7 + 8 + 6 + 7 + 8 + 8 + 6) {
        struct cr_m4v back;
        CHECK(memcmp(sp, s, 10) == 0);
        CHECK(cr_m4v_split(sp, len, &back));
        CHECK(back.count == 7 && back.head == 10);
        CHECK(back.vop[4].type == CR_VOP_P && back.vop[5].type == CR_VOP_P && back.vop[6].type == CR_VOP_P);
        cr_m4v_free(&back);
    }
    free(sp);
    cr_m4v_free(&m);

    /* only a keyframe: nothing to carry */
    static const uint8_t only_i[] = {0x00, 0x00, 0x01, 0xB0, 0x01, V(0, 0x01, 0x02)};
    CHECK(cr_m4v_split(only_i, sizeof only_i, &m));
    CHECK(cr_m4v_motion_plan(&m, NULL, 0, 4, pick) == 0);
    cr_m4v_free(&m);

    /* no VOP at all, and cut-short ones */
    static const uint8_t none[] = {0x00, 0x00, 0x01, 0xB0, 0x01, 0x02};
    CHECK(!cr_m4v_split(none, sizeof none, &m));
    static const uint8_t cut[] = {0x00, 0x00, 0x01, 0xB6};
    CHECK(cr_m4v_split(cut, sizeof cut, &m) && m.vop[0].type == -1);
    cr_m4v_free(&m);
    CHECK(cr_vop_type(cut, sizeof cut) == -1);
    CHECK(cr_vop_trim(s + 10, 7) == 7);
    CHECK(cr_vop_trim(s + 17, 13) == 8);
}

static int rm_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw)
{
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static size_t count_frames(const char *path)
{
    struct cr_argv a;
    char *out = NULL;
    char err[CR_ERR];
    cr_argv_init(&a);
    cr_argv_adds(&a, "ffprobe", "-v", "error", "-count_frames", "-select_streams", "v:0", "-show_entries",
                 "stream=nb_read_frames", "-of", "csv=p=0", path, (char *)NULL);
    size_t n = 0;
    if (cr_run(&a, &out, NULL, true, err)) {
        n = (size_t)strtoul(out, NULL, 10);
    }
    free(out);
    cr_argv_free(&a);
    return n;
}

static void test_real_stream(void)
{
    char dir[] = "/tmp/cutroom-fxtest.XXXXXX";
    char m4v[CR_PATH];
    char out[CR_PATH];
    char err[CR_ERR] = "";
    if (mkdtemp(dir) == NULL) {
        CHECK(false);
        return;
    }
    (void)cr_join(m4v, dir, "a.m4v");
    (void)cr_join(out, dir, "out.m4v");
    struct cr_argv a;
    cr_argv_init(&a);
    cr_argv_adds(&a, "nice", "ffmpeg", "-nostdin", "-v", "error", "-y", "-f", "lavfi", "-i",
                 "testsrc2=size=160x120:rate=30", "-frames:v", "20", "-c:v", "mpeg4", "-q:v", "4", "-g", "100000",
                 "-bf", "0", "-f", "m4v", m4v, (char *)NULL);
    bool made = cr_run(&a, NULL, NULL, false, err);
    cr_argv_free(&a);
    CHECK(made);
    size_t len = 0;
    char *data = made ? cr_read_file(m4v, &len, err) : NULL;
    struct cr_m4v m;
    if (data != NULL && cr_m4v_split((const uint8_t *)data, len, &m)) {
        CHECK(m.count == 20);
        CHECK(m.head > 4 && m.head < 500);
        CHECK(m.vop[0].type == CR_VOP_I);
        size_t p = 0;
        size_t total = m.head;
        for (size_t i = 0; i < m.count; i++) {
            p += m.vop[i].type == CR_VOP_P ? 1U : 0U;
            total += m.vop[i].len;
        }
        CHECK(p == 19);
        CHECK(total <= len && len - total < 64); /* only trailing header blocks were trimmed away */
        /* the keyframe-less splice: the keyframe of the first part, then 12 motion frames repeated */
        size_t pick[30];
        struct cr_bloom bl[] = {{2, 3}};
        CHECK(cr_m4v_motion_plan(&m, bl, 1, 30, pick) == 19);
        size_t sl = 0;
        uint8_t *sp = cr_m4v_splice(&m, &m, pick, 30, &sl);
        CHECK(sp != NULL);
        if (sp != NULL) {
            CHECK(cr_write_file(out, sp, sl, err));
            struct cr_m4v back;
            CHECK(cr_m4v_split(sp, sl, &back) && back.count == 50 && back.vop[20].type == CR_VOP_P);
            cr_m4v_free(&back);
            /* ffmpeg decodes what was spliced, every frame of it */
            CHECK(count_frames(out) == 50);
        }
        free(sp);
        cr_m4v_free(&m);
    } else {
        CHECK(false);
    }
    free(data);
    if (strncmp(dir, "/tmp/cutroom-fxtest.", 20) == 0) {
        (void)nftw(dir, rm_entry, 8, FTW_DEPTH | FTW_PHYS);
    }
}

int main(void)
{
    test_hand_made();
    test_real_stream();
    return check_result("test_bitstream");
}
