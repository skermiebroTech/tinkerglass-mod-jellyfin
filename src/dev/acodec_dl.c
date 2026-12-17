// SPDX-License-Identifier: AGPL-3.0-or-later
/* acodec.h on the goggles: the firmware's own copies of two open libraries, found by name at
 * run time. Only their public interfaces are used: the Fraunhofer FDK AAC decoder
 * (aacdecoder_lib.h) and BlueZ's SBC encoder (sbc.h). Nothing of either is in this repository. */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "../acodec.h"
#include "../avdtp.h"

/* aacdecoder_lib.h: TT_MP4_ADTS, AAC_DEC_OK, AAC_DEC_NOT_ENOUGH_BITS; CStreamInfo starts with these three */
#define FDK_ADTS 2
#define FDK_NOT_ENOUGH_BITS 0x1002
typedef struct { int sample_rate, frame_size, channels; } fdk_info;

struct adec {
    void *h;
    void *(*open)(int transport, unsigned layers);
    int (*fill)(void *h, unsigned char **buf, const unsigned *size, unsigned *valid);
    int (*decode)(void *h, short *pcm, int samples, unsigned flags);
    fdk_info *(*info)(void *h);
    void (*close)(void *h);
};

adec *adec_open(void) {
    void *lib = dlopen("libAACdec.so", RTLD_NOW);
    adec *d = calloc(1, sizeof *d);
    if (!lib || !d) goto fail;
    d->open = dlsym(lib, "aacDecoder_Open");
    d->fill = dlsym(lib, "aacDecoder_Fill");
    d->decode = dlsym(lib, "aacDecoder_DecodeFrame");
    d->info = dlsym(lib, "aacDecoder_GetStreamInfo");
    d->close = dlsym(lib, "aacDecoder_Close");
    if (!d->open || !d->fill || !d->decode || !d->info || !d->close) goto fail;
    d->h = d->open(FDK_ADTS, 1);
    if (d->h) return d;
fail:
    free(d);
    return NULL;
}

int adec_decode(adec *d, const uint8_t *frame, size_t len, int16_t *pcm, int *rate, int *channels) {
    unsigned char *buf = (unsigned char *)(uintptr_t)frame;
    unsigned size = (unsigned)len, valid = (unsigned)len;
    if (d->fill(d->h, &buf, &size, &valid) != 0 || valid) return -1;
    int e = d->decode(d->h, pcm, ADEC_MAX_SAMPLES, 0);
    if (e == FDK_NOT_ENOUGH_BITS) return 0;
    if (e != 0) return -1;
    const fdk_info *i = d->info(d->h);
    if (!i || i->channels < 1 || i->channels > 8 || i->frame_size < 1 || i->frame_size * i->channels > ADEC_MAX_SAMPLES || i->sample_rate < 8000) return -1;
    *rate = i->sample_rate;
    *channels = i->channels;
    return i->frame_size;
}

void adec_close(adec *d) {
    if (!d) return;
    d->close(d->h);
    free(d);
}

/* sbc.h: struct sbc_struct and the values of its fields */
typedef struct {
    unsigned long flags;
    uint8_t frequency, blocks, subbands, mode, allocation, bitpool, endian;
    void *priv, *priv_alloc_base;
} sbc_t;
enum { SBC_FREQ_44100 = 2, SBC_FREQ_48000 = 3, SBC_BLK_16 = 3, SBC_SB_8 = 1, SBC_MODE_JOINT_STEREO = 3, SBC_AM_LOUDNESS = 0, SBC_LE = 0 };

struct senc {
    sbc_t sbc;
    size_t frame;
    ssize_t (*encode)(sbc_t *sbc, const void *in, size_t in_len, void *out, size_t out_len, ssize_t *written);
    void (*finish)(sbc_t *sbc);
};

senc *senc_open(int rate, int bitpool) {
    void *lib = dlopen("libsbc.so", RTLD_NOW);
    senc *e = calloc(1, sizeof *e);
    if (!lib || !e) goto fail;
    int (*init)(sbc_t *, unsigned long) = dlsym(lib, "sbc_init");
    size_t (*frame_length)(sbc_t *) = dlsym(lib, "sbc_get_frame_length");
    size_t (*codesize)(sbc_t *) = dlsym(lib, "sbc_get_codesize");
    e->encode = dlsym(lib, "sbc_encode");
    e->finish = dlsym(lib, "sbc_finish");
    if (!init || !frame_length || !codesize || !e->encode || !e->finish || init(&e->sbc, 0) != 0) goto fail;
    e->sbc.frequency = rate == 44100 ? SBC_FREQ_44100 : SBC_FREQ_48000;
    e->sbc.blocks = SBC_BLK_16;
    e->sbc.subbands = SBC_SB_8;
    e->sbc.mode = SBC_MODE_JOINT_STEREO;
    e->sbc.allocation = SBC_AM_LOUDNESS;
    e->sbc.bitpool = (uint8_t)bitpool;
    e->sbc.endian = SBC_LE;
    e->frame = frame_length(&e->sbc);
    if (codesize(&e->sbc) == SBC_FRAME_SAMPLES * 4 && e->frame > 0) return e;
    e->finish(&e->sbc);
fail:
    free(e);
    return NULL;
}

int senc_encode(senc *e, const int16_t *pcm, uint8_t *out, size_t cap) {
    ssize_t written = 0;
    if (e->encode(&e->sbc, pcm, SBC_FRAME_SAMPLES * 4, out, cap, &written) != SBC_FRAME_SAMPLES * 4 || written <= 0) return -1;
    return (int)written;
}

size_t senc_frame_bytes(const senc *e) { return e->frame; }

void senc_close(senc *e) {
    if (!e) return;
    e->finish(&e->sbc);
    free(e);
}
