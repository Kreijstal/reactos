/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <winsock2.h>
#include "screen.h"
#include "rtsp.h"
#define RTSP_PORT 7236
#define MICE_PORT 7250
typedef struct
{
    SOCKET control, media, link;
    struct sockaddr_in peer;
    int remoteStop;
    unsigned packets;
} TRANSPORT;

int CastConnect(SOCKET sock, const struct sockaddr_in *address);
int CastWrite(SOCKET sock, const uint8_t *data, size_t length);
int CastControl(void *context, const uint8_t *data, size_t length);
DWORD CastInterface(DWORD peer);
SOCKET CastAccept(SOCKET listener, TRANSPORT *t, SOCKET discover);
SOCKET CastAdvertise(DWORD local);
void CastAnswer(SOCKET socket, DWORD peer);
int CastReceiveStop(SOCKET link);
