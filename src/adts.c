// SPDX-License-Identifier: AGPL-3.0-or-later
#include "adts.h"

int adts_parse(const uint8_t *p, size_t len, adts_frame *f) {
    static const int rates[16] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350, 0, 0, 0 };
    if (len < 7) return len && p[0] != 0xff ? -1 : 0;
    if (p[0] != 0xff || (p[1] & 0xf6) != 0xf0) return -1;       /* sync word, layer 0 */
    f->rate = rates[(p[2] >> 2) & 15];
    f->channels = ((p[2] & 1) << 2) | (p[3] >> 6);
    f->len = ((size_t)(p[3] & 3) << 11) | ((size_t)p[4] << 3) | (p[5] >> 5);
    f->samples = 1024 * ((p[6] & 3) + 1);
    size_t header = p[1] & 1 ? 7 : 9;                           /* with a CRC when protection_absent is 0 */
    if (!f->rate || f->len <= header) return -1;
    return f->len <= len ? 1 : 0;
}
