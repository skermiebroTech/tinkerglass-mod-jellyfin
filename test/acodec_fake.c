// SPDX-License-Identifier: AGPL-3.0-or-later
/* acodec.h for the host tests. The decoder gives 1024 samples for each channel, all with the
 * number of the frame (1, 2, ...), at the rate and channels of the ADTS header; a frame whose
 * first data byte is 0xEE is not decoded. The encoder's frame is 16 bytes: a mark, then the
 * first left sample. */
#include <stdlib.h>
#include <string.h>
#include "acodec.h"
#include "adts.h"
#include "avdtp.h"

struct adec { int n; };
struct senc { int rate; };

adec *adec_open(void) { return getenv("ADEC_FAIL") ? NULL : calloc(1, sizeof(adec)); }

int adec_decode(adec *d, const uint8_t *frame, size_t len, int16_t *pcm, int *rate, int *channels) {
    adts_frame f;
    if (adts_parse(frame, len, &f) != 1 || f.channels < 1 || f.channels > 2) return -1;
    d->n++;
    if (len > 7 && frame[7] == 0xEE) return -1;
    for (int i = 0; i < 1024 * f.channels; i++) pcm[i] = (int16_t)d->n;
    *rate = f.rate;
    *channels = f.channels;
    return 1024;
}

void adec_close(adec *d) { free(d); }

senc *senc_open(int rate, int bitpool) {
    (void)bitpool;
    senc *e = calloc(1, sizeof *e);
    e->rate = rate;
    return e;
}

int senc_encode(senc *e, const int16_t *pcm, uint8_t *out, size_t cap) {
    (void)e;
    if (cap < 16) return -1;
    memset(out, 0, 16);
    out[0] = 0x9c;
    out[1] = (uint8_t)pcm[0];
    out[2] = (uint8_t)(pcm[0] >> 8);
    return 16;
}

size_t senc_frame_bytes(const senc *e) { (void)e; return 16; }
void senc_close(senc *e) { free(e); }
