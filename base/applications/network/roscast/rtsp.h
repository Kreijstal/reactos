/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "cast.h"

/* Session for one selected receiver. The transport always sends to the
 * configured peer, never to an address from an RTSP header. */
typedef struct
{
    CAST_SEND send;
    void *context;
    char url[96], session[48];
    uint16_t serverPort, clientPort;
    unsigned cseq, pending;
    int options, answered, setup, playing, idr, done, stopping;
    int audio;
    int receiver, configured, allowAudio;
    /* A non-null callback requires authentication before SETUP. A sink
     * advertises the provider's TCP listener in its M3 response. */
    int (*authenticate)(void *provider, uint16_t port);
    void *provider;
    uint16_t protectionPort;
    char input[16385];
    size_t used;
} WFD;

int WfdStart(WFD *wfd, const char *localIp, uint16_t serverPort, uint32_t session,
             CAST_SEND send, void *context);
int WfdInput(WFD *wfd, const uint8_t *input, size_t length);
int WfdKeepalive(WFD *wfd);
int WfdSink(WFD *wfd, uint16_t port, int audio, CAST_SEND send, void *context);
int WfdStop(WFD *wfd);
int WfdRequestKeyFrame(WFD *wfd);
size_t WfdInfrastructureMessage(uint8_t *packet, const uint8_t *sourceId, int stop);
