/* test_curve: curves, command splitting, file-name helpers and the stream-rot plans (all pure). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "curve.h"
#include "fxutil.h"

static bool near(double a, double b)
{
    return fabs(a - b) < 1e-9;
}

static void test_curve(void)
{
    struct cr_curve c;
    char err[CR_ERR] = "";
    CHECK(cr_curve_parse("0:0.1,60:0.5", &c, err));
    CHECK(c.n == 2);
    CHECK(near(cr_curve_at(&c, -5.0), 0.1));
    CHECK(near(cr_curve_at(&c, 0.0), 0.1));
    CHECK(near(cr_curve_at(&c, 30.0), 0.3));
    CHECK(near(cr_curve_at(&c, 60.0), 0.5));
    CHECK(near(cr_curve_at(&c, 999.0), 0.5));
    CHECK(cr_curve_parse(" 1 : 2 , 3:4 ,5:0 ", &c, err));
    CHECK(c.n == 3 && near(cr_curve_at(&c, 4.0), 2.0));
    CHECK(cr_curve_parse("2:7", &c, err));
    CHECK(near(cr_curve_at(&c, 0.0), 7.0) && near(cr_curve_at(&c, 9.0), 7.0));
    CHECK(!cr_curve_parse("", &c, err));
    CHECK(!cr_curve_parse("1", &c, err));
    CHECK(!cr_curve_parse("1:", &c, err));
    CHECK(!cr_curve_parse("1:2,1:3", &c, err));
    CHECK(!cr_curve_parse("2:2,1:3", &c, err));
    CHECK(!cr_curve_parse("1:2;3:4", &c, err));
    CHECK(!cr_curve_parse("a:b", &c, err));
    CHECK(err[0] != '\0');
}

static void test_helpers(void)
{
    struct cr_argv a;
    char err[CR_ERR] = "";
    cr_argv_init(&a);
    CHECK(fx_split_cmd("python r.py --from {from}  --name 'a b' \"c \\\"d\\\"\" e\\ f ''", &a, err));
    CHECK(a.n == 9);
    if (a.n == 9) {
        CHECK(strcmp(a.v[0], "python") == 0 && strcmp(a.v[5], "a b") == 0 && strcmp(a.v[6], "c \"d\"") == 0);
        CHECK(strcmp(a.v[7], "e f") == 0 && strcmp(a.v[8], "") == 0 && strcmp(a.v[3], "{from}") == 0);
    }
    cr_argv_free(&a);
    cr_argv_init(&a);
    CHECK(!fx_split_cmd("a 'b", &a, err));
    cr_argv_free(&a);
    cr_argv_init(&a);
    CHECK(!fx_split_cmd("   ", &a, err));
    cr_argv_free(&a);

    char part[CR_PATH];
    CHECK(fx_part_name("/x/clip.mp4", part) && strcmp(part, "/x/clip.part.mp4") == 0);
    CHECK(fx_part_name("/x.d/clip", part) && strcmp(part, "/x.d/clip.part") == 0);
    CHECK(fx_part_name("clip.tar.gz", part) && strcmp(part, "clip.tar.part.gz") == 0);
    CHECK(fx_ext_in("A.MTS", "mts,mp4") && fx_ext_in("b.mp4", "mts,mp4") && !fx_ext_in("c.txt", "mts,mp4"));
    CHECK(!fx_ext_in("mts", "mts") && !fx_ext_in("x.mt", "mts,mp4") && fx_ext_in("x.anything", NULL));
}

static void test_rot_plan(void)
{
    struct cr_curve level;
    char err[CR_ERR] = "";
    CHECK(cr_curve_parse("0:0.1,60:0.9", &level, err));
    struct fx_rot_plan p1;
    struct fx_rot_plan p2;
    struct fx_rot_plan p3;
    struct cr_rng r1;
    struct cr_rng r2;
    struct cr_rng r3;
    size_t frames = 60 * 30;
    cr_rng_seed(&r1, 17);
    cr_rng_seed(&r2, 17);
    cr_rng_seed(&r3, 18);
    CHECK(fx_rot_plan_make(&r1, &level, -1.0, 30.0, frames, &p1));
    CHECK(fx_rot_plan_make(&r2, &level, -1.0, 30.0, frames, &p2));
    CHECK(fx_rot_plan_make(&r3, &level, -1.0, 30.0, frames, &p3));
    CHECK(strcmp(p1.zones, p2.zones) == 0);
    CHECK(memcmp(p1.mult, p2.mult, frames * sizeof *p1.mult) == 0);
    CHECK(p1.key_count == p2.key_count && memcmp(p1.keys, p2.keys, p1.key_count * sizeof *p1.keys) == 0);
    CHECK(strcmp(p1.zones, p3.zones) != 0);
    CHECK(p1.dips > 3 && p1.zones[0] != '\0' && p1.key_count > 3);
    for (size_t i = 0; i < frames; i++) {
        CHECK(p1.mult[i] > 0.0F && p1.mult[i] <= 1.0F);
    }
    for (size_t i = 1; i < p1.key_count; i++) {
        CHECK(p1.keys[i] - p1.keys[i - 1] >= 3.0 - 1e-9 && p1.keys[i - 1] >= 2.0);
    }
    CHECK(p1.keys[p1.key_count - 1] < 60.0);
    /* a dip is shorter than the calm after it: most frames are clean */
    size_t dipped = 0;
    for (size_t i = 0; i < frames; i++) {
        dipped += p1.mult[i] < 0.999F ? 1U : 0U;
    }
    CHECK(dipped > 0 && dipped < frames / 2);
    char *keys = fx_rot_keys_text(&p1);
    CHECK(keys != NULL && strchr(keys, ',') != NULL);
    free(keys);

    /* starved all the time after 30 s: the second half is one long run of low budget */
    struct fx_rot_plan p4;
    struct cr_rng r4;
    cr_rng_seed(&r4, 17);
    CHECK(fx_rot_plan_make(&r4, &level, 30.0, 30.0, frames, &p4));
    size_t low = 0;
    for (size_t i = 30 * 30; i < frames; i++) {
        low += p4.mult[i] < 0.999F ? 1U : 0U;
    }
    CHECK(low == frames - 30 * 30);
    /* no key frames or zones in an empty plan */
    struct fx_rot_plan p5;
    struct cr_curve zero;
    struct cr_rng r5;
    CHECK(cr_curve_parse("0:0", &zero, err));
    cr_rng_seed(&r5, 1);
    CHECK(fx_rot_plan_make(&r5, &zero, -1.0, 30.0, 20, &p5));
    char *k5 = fx_rot_keys_text(&p5);
    CHECK(k5 != NULL && strcmp(k5, "9999") == 0);
    free(k5);
    fx_rot_plan_free(&p1);
    fx_rot_plan_free(&p2);
    fx_rot_plan_free(&p3);
    fx_rot_plan_free(&p4);
    fx_rot_plan_free(&p5);
}

static void test_damage(void)
{
    uint8_t a[2000];
    uint8_t b[2000];
    uint8_t keyframe[2000];
    struct cr_rng r1;
    struct cr_rng r2;
    size_t hits_a = 0;
    size_t hits_b = 0;
    cr_rng_seed(&r1, 5);
    cr_rng_seed(&r2, 5);
    for (int round = 0; round < 400; round++) {
        memset(a, 0x55, sizeof a);
        memset(b, 0x55, sizeof b);
        memset(keyframe, 0x55, sizeof keyframe);
        size_t ha = fx_rot_damage(&r1, a, sizeof a, 1, 1.0, true);
        size_t hb = fx_rot_damage(&r2, b, sizeof b, 1, 1.0, true);
        CHECK(ha == hb && memcmp(a, b, sizeof a) == 0);
        hits_a += ha;
        hits_b += hb;
        /* a keyframe and a short VOP are never touched */
        CHECK(fx_rot_damage(&r1, keyframe, sizeof keyframe, 0, 1.0, true) == 0);
        CHECK(fx_rot_damage(&r1, keyframe, 300, 1, 1.0, true) == 0);
        size_t changed = 0;
        for (size_t i = 0; i < sizeof a; i++) {
            changed += a[i] != 0x55 ? 1U : 0U;
        }
        CHECK(changed <= ha);
        CHECK(a[0] == 0x55 && a[sizeof a - 1] == 0x55 && a[100] == 0x55); /* the head of the VOP is spared */
        size_t untouched = 0;
        for (size_t i = 0; i < sizeof keyframe; i++) {
            untouched += keyframe[i] == 0x55 ? 1U : 0U;
        }
        CHECK(untouched == sizeof keyframe);
    }
    CHECK(hits_a > 20 && hits_a == hits_b);
    /* a clean stream (level 0, not starved) is hit far less often than a starved one at level 1 */
    struct cr_rng r3;
    cr_rng_seed(&r3, 5);
    size_t calm = 0;
    for (int round = 0; round < 400; round++) {
        memset(a, 0x55, sizeof a);
        calm += fx_rot_damage(&r3, a, sizeof a, 1, 0.0, false) > 0 ? 1U : 0U;
    }
    CHECK(calm < 20);
}

int main(void)
{
    test_curve();
    test_helpers();
    test_rot_plan();
    test_damage();
    return check_result("test_curve");
}
