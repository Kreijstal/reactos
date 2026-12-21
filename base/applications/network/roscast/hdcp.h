/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include "screen.h"

/* ABI for a provisioned HDCP transmitter or receiver. IPv4 addresses are
 * network order, TCP ports are host order. The receiver opens its listener
 * during Open, accepts only the given peer and sets *port. Authenticate
 * completes the separate TCP exchange or fails within the deadline.
 * All callbacks are synchronous. Secrets stay entirely in the provider.
 *
 * Send accepts one Annex B access unit or 480 interleaved stereo frames
 * (S16LE, 48 kHz), timestamps in 90 kHz ticks. The provider owns protected
 * PES framing, stream counters, RTP sequencing and key renewal. Its output
 * callback accepts complete protected RTP packets for this peer only.
 * Receive consumes complete RTP packets and renders to a protected surface
 * associated with the window. It reports newly presented video pictures
 * and audio blocks. Never return plaintext to the player. A loss of
 * authentication or of the protected output path must fail synchronously.
 */
typedef struct
{
    DWORD size;
    void *(WINAPI *Open)(BOOL sink, DWORD local, DWORD peer, USHORT *port);
    BOOL (WINAPI *Authenticate)(void *session, USHORT port, DWORD timeoutMs);
    BOOL (WINAPI *Send)(void *session, BOOL audio, BOOL withAudio, const void *data, DWORD size,
                        DWORD timestamp, CAST_SEND output, void *context);
    BOOL (WINAPI *Receive)(void *session, HWND window, BOOL withAudio, const void *packet,
                           DWORD size, unsigned *pictures, unsigned *blocks);
    void (WINAPI *Close)(void *session);
} CAST_HDCP_V1;

typedef struct
{
    HMODULE library;
    CAST_HDCP_V1 api;
    void *session;
    USHORT port;
} CAST_PROTECTION;

int CastLoadProtection(CAST_PROTECTION *protection, int sink);
int CastAuthenticate(void *protection, uint16_t port);
void CastUnloadProtection(CAST_PROTECTION *protection);
