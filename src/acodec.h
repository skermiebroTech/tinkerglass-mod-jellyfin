// SPDX-License-Identifier: AGPL-3.0-or-later
/* The two audio codecs of the sound path. On the goggles both come from libraries of the
 * firmware (src/dev/acodec_dl.c). */
#ifndef JF_ACODEC_H
#define JF_ACODEC_H
#include <stddef.h>
#include <stdint.h>

#define ADEC_MAX_SAMPLES (2048 * 8)     /* one frame: 2048 samples (SBR) for each of up to 8 channels */

typedef struct adec adec;
adec *adec_open(void);
/* One ADTS frame to interleaved 16-bit PCM: the samples for each channel, or -1. */
int adec_decode(adec *d, const uint8_t *frame, size_t len, int16_t *pcm, int *rate, int *channels);
void adec_close(adec *d);

typedef struct senc senc;
/* SBC, joint stereo, 16 blocks, 8 subbands, loudness. */
senc *senc_open(int rate, int bitpool);
/* SBC_FRAME_SAMPLES stereo frames to one SBC frame: its length, or -1. */
int senc_encode(senc *e, const int16_t *pcm, uint8_t *out, size_t cap);
size_t senc_frame_bytes(const senc *e);
void senc_close(senc *e);

#endif
