/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "cast.h"
typedef struct CAST_DECODER CAST_DECODER;

typedef int (*CAST_DISPLAY)(void *context, const uint32_t *bgra);
typedef int (*CAST_PLAY)(void *context, const int16_t *samples);
CAST_DECODER *CastDecoder(CAST_DISPLAY display, CAST_PLAY play, void *context);
void CastFreeDecoder(CAST_DECODER *decoder);
int CastReceive(CAST_DECODER *decoder, const uint8_t *packet, size_t length);
int CastFlush(CAST_DECODER *decoder);
