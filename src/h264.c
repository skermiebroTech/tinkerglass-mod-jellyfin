// SPDX-License-Identifier: AGPL-3.0-or-later
#include "h264.h"
#include <string.h>

typedef struct { const uint8_t *p; size_t bits, pos; int bad; } bitr;

static unsigned bit(bitr *b) {
    if (b->pos >= b->bits) { b->bad = 1; return 0; }
    unsigned v = (b->p[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
    b->pos++;
    return v;
}

static unsigned bits(bitr *b, int n) {
    unsigned v = 0;
    while (n--) v = v << 1 | bit(b);
    return v;
}

static unsigned ue(bitr *b) {
    int zeros = 0;
    while (!bit(b)) {
        if (b->bad || ++zeros > 31) { b->bad = 1; return 0; }
    }
    return zeros ? ((1u << zeros) - 1) + bits(b, zeros) : 0;
}

static int se(bitr *b) {
    unsigned v = ue(b);
    return v & 1 ? (int)((v + 1) / 2) : -(int)(v / 2);
}

static void skip_scaling_list(bitr *b, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size && !b->bad; j++) {
        if (next) next = (last + se(b) + 256) % 256;
        last = next ? next : last;
    }
}

static int parse_sps(const uint8_t *rbsp, size_t len, h264_sps *s) {
    bitr b = { rbsp, len * 8, 0, 0 };
    memset(s, 0, sizeof *s);
    s->profile = (int)bits(&b, 8);
    bits(&b, 8);                        /* constraint flags */
    s->level = (int)bits(&b, 8);
    ue(&b);                             /* seq_parameter_set_id */
    unsigned chroma = 1;
    int separate = 0;
    switch (s->profile) {
    case 100: case 110: case 122: case 244: case 44: case 83: case 86: case 118: case 128: case 138: case 139: case 134: case 135:
        chroma = ue(&b);
        if (chroma > 3) return -1;
        if (chroma == 3) separate = (int)bit(&b);
        ue(&b);                         /* bit_depth_luma_minus8 */
        ue(&b);                         /* bit_depth_chroma_minus8 */
        bit(&b);                        /* qpprime_y_zero_transform_bypass_flag */
        if (bit(&b))                    /* seq_scaling_matrix_present_flag */
            for (int i = 0; i < (chroma != 3 ? 8 : 12); i++)
                if (bit(&b)) skip_scaling_list(&b, i < 6 ? 16 : 64);
    }
    ue(&b);                             /* log2_max_frame_num_minus4 */
    unsigned poc = ue(&b);
    if (poc == 0) {
        ue(&b);
    } else if (poc == 1) {
        bit(&b);
        se(&b);
        se(&b);
        unsigned n = ue(&b);
        if (n > 255) return -1;
        while (n-- && !b.bad) se(&b);
    } else if (poc != 2) {
        return -1;
    }
    s->refs = (int)ue(&b);
    bit(&b);                            /* gaps_in_frame_num_value_allowed_flag */
    unsigned mbs_w = ue(&b) + 1, map_h = ue(&b) + 1;
    unsigned frame_only = bit(&b);
    if (!frame_only) bit(&b);           /* mb_adaptive_frame_field_flag */
    s->interlaced = !frame_only;
    bit(&b);                            /* direct_8x8_inference_flag */
    unsigned left = 0, right = 0, top = 0, bottom = 0;
    if (bit(&b)) {
        left = ue(&b);
        right = ue(&b);
        top = ue(&b);
        bottom = ue(&b);
    }
    if (b.bad || mbs_w > 1024 || map_h > 1024) return -1;
    unsigned array_type = separate ? 0 : chroma;
    unsigned unit_x = array_type == 1 || array_type == 2 ? 2 : 1;
    unsigned unit_y = (array_type == 1 ? 2 : 1) * (2 - frame_only);
    unsigned w = mbs_w * 16, h = map_h * 16 * (2 - frame_only);
    if (left > 8192 || right > 8192 || top > 8192 || bottom > 8192) return -1;
    if ((left + right) * unit_x >= w || (top + bottom) * unit_y >= h) return -1;
    s->width = (int)(w - (left + right) * unit_x);
    s->height = (int)(h - (top + bottom) * unit_y);
    return 0;
}

int h264_find_sps(const uint8_t *unit, size_t len, h264_sps *out) {
    for (size_t i = 0; i + 4 < len; i++) {
        if (unit[i] || unit[i + 1] || unit[i + 2] != 1) continue;
        if ((unit[i + 3] & 0x1f) != 7) { i += 2; continue; }
        /* the payload up to the next start code, without the emulation prevention bytes */
        uint8_t rbsp[256];
        size_t n = 0;
        int zeros = 0;
        for (size_t k = i + 4; k < len && n < sizeof rbsp; k++) {
            if (zeros >= 2 && unit[k] == 1) break;
            if (zeros >= 2 && unit[k] == 3) { zeros = 0; continue; }
            zeros = unit[k] ? 0 : zeros + 1;
            rbsp[n++] = unit[k];
        }
        return parse_sps(rbsp, n, out) == 0 ? 1 : -1;
    }
    return 0;
}
