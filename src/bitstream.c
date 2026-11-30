#include "bitstream.h"

#include <stdlib.h>
#include <string.h>

static const uint8_t VOP_CODE[4] = {0x00, 0x00, 0x01, 0xB6};

/* the next 00 00 01 B6 at or after `from`, or size */
static size_t find_vop(const uint8_t *d, size_t size, size_t from)
{
    while (from + 4 <= size) {
        const uint8_t *p = memchr(d + from, 0x00, size - from - 3);
        if (p == NULL) {
            break;
        }
        size_t i = (size_t)(p - d);
        if (memcmp(d + i, VOP_CODE, 4) == 0) {
            return i;
        }
        from = i + 1;
    }
    return size;
}

int cr_vop_type(const uint8_t *vop, size_t len)
{
    if (len < 5 || memcmp(vop, VOP_CODE, 4) != 0) {
        return -1;
    }
    return vop[4] >> 6;
}

static bool is_header_code(uint8_t c)
{
    return c == 0xB3 || c == 0xB0 || c == 0x00 || c == 0x20 || c == 0xB1 || c == 0xB2 || c == 0xB5;
}

size_t cr_vop_trim(const uint8_t *chunk, size_t len)
{
    size_t end = len;
    for (size_t i = 4; i + 4 <= end; i++) {
        if (chunk[i] == 0x00 && chunk[i + 1] == 0x00 && chunk[i + 2] == 0x01 && is_header_code(chunk[i + 3])) {
            end = i;
            break;
        }
    }
    return end;
}

bool cr_m4v_split(const uint8_t *data, size_t size, struct cr_m4v *out)
{
    memset(out, 0, sizeof *out);
    size_t count = 0;
    for (size_t i = find_vop(data, size, 0); i < size; i = find_vop(data, size, i + 4)) {
        count++;
    }
    if (count == 0) {
        return false;
    }
    struct cr_vop *v = calloc(count, sizeof *v);
    if (v == NULL) {
        return false;
    }
    size_t k = 0;
    size_t at = find_vop(data, size, 0);
    out->head = at;
    while (at < size && k < count) {
        size_t next = find_vop(data, size, at + 4);
        v[k].off = at;
        v[k].len = cr_vop_trim(data + at, next - at);
        v[k].type = cr_vop_type(data + at, v[k].len);
        k++;
        at = next;
    }
    out->data = data;
    out->size = size;
    out->vop = v;
    out->count = count;
    return true;
}

void cr_m4v_free(struct cr_m4v *m)
{
    free(m->vop);
    memset(m, 0, sizeof *m);
}

size_t cr_m4v_motion_plan(const struct cr_m4v *b, const struct cr_bloom *bloom, size_t nbloom, size_t n,
                          size_t *pick)
{
    size_t motion = 0;
    for (size_t i = 0; i < b->count; i++) {
        motion += b->vop[i].type != CR_VOP_I ? 1U : 0U;
    }
    if (motion == 0 || n == 0) {
        return motion;
    }
    size_t out = 0;
    size_t k = 0;
    size_t last = 0;
    for (size_t i = 0; i < b->count && out < n; i++) {
        if (b->vop[i].type == CR_VOP_I) {
            continue;
        }
        size_t repeats = 0;
        for (size_t j = nbloom; j > 0; j--) {
            if (bloom[j - 1].at == k) {
                repeats = bloom[j - 1].repeats;
                break;
            }
        }
        for (size_t r = 0; r <= repeats && out < n; r++) {
            pick[out++] = i;
        }
        last = i;
        k++;
    }
    while (out < n) {
        pick[out++] = last;
    }
    return motion;
}

uint8_t *cr_m4v_splice(const struct cr_m4v *a, const struct cr_m4v *b, const size_t *pick, size_t npick,
                       size_t *len)
{
    size_t total = a->head;
    for (size_t i = 0; i < a->count; i++) {
        total += a->vop[i].len;
    }
    for (size_t i = 0; i < npick; i++) {
        total += b->vop[pick[i]].len;
    }
    uint8_t *out = malloc(total > 0 ? total : 1);
    if (out == NULL) {
        return NULL;
    }
    size_t at = 0;
    memcpy(out, a->data, a->head);
    at = a->head;
    for (size_t i = 0; i < a->count; i++) {
        memcpy(out + at, a->data + a->vop[i].off, a->vop[i].len);
        at += a->vop[i].len;
    }
    for (size_t i = 0; i < npick; i++) {
        memcpy(out + at, b->data + b->vop[pick[i]].off, b->vop[pick[i]].len);
        at += b->vop[pick[i]].len;
    }
    *len = at;
    return out;
}
