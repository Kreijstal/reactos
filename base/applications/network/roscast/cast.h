/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>

#define VDP_WIDTH 176
#define VDP_HEIGHT 144
#define VDP_BYTES 1600 /* Level 10, 64 kbit/s at five pictures per second */
#define WFD_WIDTH 640
#define WFD_HEIGHT 480

/* Pictures are contiguous, top-down Y, U, V planes with 4:2:0 sampling. */
void CastConvert(uint8_t *yuv, const uint8_t *bgra, unsigned width, unsigned height);
size_t VdpEncode(uint8_t *picture, const uint8_t *yuv, uint8_t temporal);

typedef struct CAST_ENCODER CAST_ENCODER;
CAST_ENCODER *CastCreateEncoder(void);
void CastFreeEncoder(CAST_ENCODER *encoder);
int CastEncode(CAST_ENCODER *encoder, uint8_t *yuv, int idr, uint8_t **data);

typedef int (*CAST_SEND)(void *context, const uint8_t *data, size_t length);
typedef struct
{
    CAST_SEND send;
    void *context;
    uint32_t ssrc;
    uint16_t sequence;
    uint8_t pat, pmt, video;
    uint8_t audio, audioCounter;
} CAST_MUX;

int CastMux(CAST_MUX *mux, const uint8_t *data, size_t length, uint32_t clock);
int CastMuxAudio(CAST_MUX *mux, const int16_t *samples, uint32_t clock);
