/* bitstream: MPEG-4 part 2 elementary streams (.m4v) cut into a header and VOPs, and spliced again.
 * Pure functions over byte buffers; nothing here runs a program. */
#ifndef CR_BITSTREAM_H
#define CR_BITSTREAM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { CR_VOP_I = 0, CR_VOP_P = 1, CR_VOP_B = 2, CR_VOP_S = 3 };

struct cr_vop {
    size_t off; /* where the VOP starts in the stream (at its 00 00 01 B6) */
    size_t len; /* its length with any trailing header block cut off */
    int type;   /* CR_VOP_*, from the two bits after the start code; -1 when the VOP is cut short */
};

struct cr_m4v {
    const uint8_t *data; /* the stream (not owned) */
    size_t size;
    size_t head;         /* bytes before the first VOP: the sequence and object-layer headers */
    struct cr_vop *vop;  /* owned */
    size_t count;
};

/* Splits at every VOP start code 00 00 01 B6. false when there is none (or out of memory). */
bool cr_m4v_split(const uint8_t *data, size_t size, struct cr_m4v *out);
void cr_m4v_free(struct cr_m4v *m);

/* The coding type of a VOP (CR_VOP_*), -1 when it is too short or does not start with the code. */
int cr_vop_type(const uint8_t *vop, size_t len);
/* The length of a chunk that was cut at a VOP start code but carries the header of what follows
 * (group-of-VOP B3, sequence B0, object 00, layer 20, and B1/B2/B5) at its tail: the part before it. */
size_t cr_vop_trim(const uint8_t *chunk, size_t len);

/* A repeated motion frame: the k-th non-key VOP is used 1 + repeats times. */
struct cr_bloom {
    size_t at;
    size_t repeats;
};

/* Which VOP of `b` goes where in a stream of n frames that must carry b's motion but not its
 * keyframe: the non-key VOPs in order, each repeated as the bloom says (the last entry for an
 * index wins), padded with the last one and cut to n. pick[k] is an index into b->vop. Returns
 * the number of non-key VOPs b has (0 = nothing to use, pick untouched). */
size_t cr_m4v_motion_plan(const struct cr_m4v *b, const struct cr_bloom *bloom, size_t nbloom, size_t n,
                          size_t *pick);

/* The spliced stream: the header of `a`, all of a's VOPs, then b's VOPs named by pick. One
 * allocation (to be freed), its length in *len; NULL when out of memory. */
uint8_t *cr_m4v_splice(const struct cr_m4v *a, const struct cr_m4v *b, const size_t *pick, size_t npick,
                       size_t *len);

#endif
