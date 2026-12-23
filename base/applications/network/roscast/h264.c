/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "cast.h"
#include <stdlib.h>
#include <string.h>

#define H264E_SVC_API 0
#define H264E_MAX_THREADS 0
#define H264E_ENABLE_DENOISE 0
#define MINIH264_IMPLEMENTATION
#if defined(_MSC_VER) && defined(_M_ARM)
/* minih264 expects the intrinsics of other compilers if __arm__ is defined. Use its C code. */
#include <intrin.h>
#undef __arm__
#endif
#include <minih264e.h>

struct CAST_ENCODER
{
    H264E_persist_t *state;
    H264E_scratch_t *scratch;
};

static void *Align16(void *p)
{
    return (void *)(((uintptr_t)p + 15) & ~(uintptr_t)15);
}

CAST_ENCODER *CastCreateEncoder(void)
{
    H264E_create_param_t params = {0};
    CAST_ENCODER *enc;
    int state, scratch;
    params.width = WFD_WIDTH;
    params.height = WFD_HEIGHT;
    params.gop = 60;
    params.const_input_flag = 1;
    params.vbv_size_bytes = 1500000; /* Constrained Baseline level 3.1 */
    if (H264E_sizeof(&params, &state, &scratch))
        return NULL;
    enc = calloc(1, sizeof(*enc) + state + scratch + 30);
    if (!enc)
        return NULL;
    enc->state = Align16(enc + 1);
    enc->scratch = Align16((uint8_t *)enc->state + state);
    if (H264E_init(enc->state, &params))
    {
        free(enc);
        return NULL;
    }
    return enc;
}

void CastFreeEncoder(CAST_ENCODER *enc)
{
    free(enc);
}

int CastEncode(CAST_ENCODER *enc, uint8_t *yuv, int idr, uint8_t **data)
{
    H264E_io_yuv_t frame;
    H264E_run_param_t run = {0};
    int length;

    frame.yuv[0] = yuv;
    frame.yuv[1] = yuv + WFD_WIDTH * WFD_HEIGHT;
    frame.yuv[2] = frame.yuv[1] + WFD_WIDTH * WFD_HEIGHT / 4;
    frame.stride[0] = WFD_WIDTH;
    frame.stride[1] = frame.stride[2] = WFD_WIDTH / 2;
    run.frame_type = idr ? H264E_FRAME_TYPE_KEY : H264E_FRAME_TYPE_DEFAULT;
    run.encode_speed = H264E_SPEED_FASTEST;
    run.desired_frame_bytes = 10000;
    run.qp_min = 18;
    run.qp_max = 44;
    if (H264E_encode(enc->state, enc->scratch, &run, &frame, data, &length))
        return 0;
    return length;
}
