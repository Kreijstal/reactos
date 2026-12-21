/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "cast.h"

int CastCanceled(void);
int CastCapture(uint8_t *yuv, unsigned width, unsigned height);
int CastBluetooth(uint64_t address, unsigned duration);
typedef struct CAST_AUDIO CAST_AUDIO;
CAST_AUDIO *CastAudioOpen(void);
int CastAudioRead(CAST_AUDIO *audio, const int16_t **samples);
void CastAudioClose(CAST_AUDIO *audio);
#define CAST_SOUND 1
#define CAST_HDCP 2
int CastDisplay(const char *address, unsigned duration, int infrastructure, unsigned flags);
int CastListen(const char *address, unsigned duration, int infrastructure, unsigned flags);
int CastDiscover(const char *name, char *address);
int CastDirect(const char *operation, const char *iface, const char *arg);
