// SPDX-License-Identifier: AGPL-3.0-or-later
/* What hwdec.c and dispout.c (copies from PC Display, see README.md) take from PC Display's
 * bridge.h. The declarations of hwdec and dispout are PC Display's; nothing else is here. */
#ifndef JF_VID_BRIDGE_H
#define JF_VID_BRIDGE_H
#include <stddef.h>
#include <stdint.h>

enum { eyepiece_rpc_v1_Codec_CODEC_H264 = 0, eyepiece_rpc_v1_Codec_CODEC_HEVC = 1 };

uint64_t now_us(void);
const char *tmp_path(const char *name);
void vlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

typedef struct {
    const uint8_t *y, *u, *v;
    int ys, us, vs;
    int cstep;
    int w, h;
    int full_range;
} yuv_img_t;
/* The pane path of hwdec.c: not used by this mod, vout_hw.c answers -1. */
int yuv_packed_alpha_to_bgra_staged(const yuv_img_t *img, uint8_t *staging, size_t staging_size,
                                    uint8_t *dst, int dst_stride, int threads, uint8_t alpha);
int yuv_opaque_to_rgbx_staged(const yuv_img_t *img, uint8_t *staging, size_t staging_size,
                              uint8_t *dst, int dst_stride, int threads);

typedef struct hwdec hwdec_t;
typedef void (*hwdec_frame_cb)(void *user, const yuv_img_t *img, uint64_t pts, uint32_t convert_us);
typedef struct {
    int no_reorder, flag24, val2c;
    int direct_vops;
    int stereo;
    int pane_output;
    int pane_opaque;
    uint8_t pane_alpha;
    int pane_x, pane_y, pane_w, pane_h;
    int cvt_threads;
    int (*prepare_output)(void *user);
    int (*skip_output)(void *user);
    void (*output_error)(void *user);
} hwdec_tune_t;
hwdec_t *hwdec_open(int codec, int w, int h, int nframes, int sync_dir,
                    const hwdec_tune_t *tune, hwdec_frame_cb cb, void *user);
int  hwdec_submit(hwdec_t *d, const uint8_t *au, int len, uint64_t pts);
int  hwdec_move_overlay(hwdec_t *d, int x, int y);
int  hwdec_set_overlay_alpha(hwdec_t *d, uint8_t alpha);
int  hwdec_drain_overlay(hwdec_t *d);
void hwdec_stop_overlay(hwdec_t *d);
int  hwdec_reconfigure_close(hwdec_t *d);

typedef struct dispout dispout_t;
typedef void (*dispout_release_cb)(void *user, void *fb);
dispout_t *dispout_open(int vop_mask, int src_w, int src_h, int stereo_res,
                        dispout_release_cb release, void *user);
dispout_t *dispout_open_pane(int w, int h, int x, int y, int opaque, uint8_t alpha,
                            dispout_release_cb release, void *user);
int  dispout_move_pane(dispout_t *o, int x, int y);
int  dispout_set_pane_alpha(dispout_t *o, uint8_t alpha);
enum { DISPOUT_PUSH_OK = 0, DISPOUT_PUSH_ERROR = -1, DISPOUT_PUSH_REJECTED = -2 };
int  dispout_push(dispout_t *o, void *fb);
int  dispout_close_checked(dispout_t *o);
void dispout_stereo_off(void);
void dispout_reset_stale_3d(void);
int  hwdec_hal_init(void);

#endif
