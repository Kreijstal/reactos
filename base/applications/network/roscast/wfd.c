/* SPDX-License-Identifier: GPL-3.0-or-later
 * One explicitly selected Wi-Fi Display receiver. The infrastructure
 * extension initiates the connection on 7250. Both modes use reverse RTSP.
 */
#include "net.h"
#include "hdcp.h"
#include <iphlpapi.h>
#include <rpc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Watch the infrastructure channel alongside RTSP. Give a receiver's
 * Stop Projection priority over subsequent display updates. */
static int Wait(SOCKET socket, unsigned timeout, int writing, SOCKET link)
{
    fd_set ready, errors;
    struct timeval t;
    int result;

    FD_ZERO(&ready);
    FD_SET(socket, &ready);
    if (link != INVALID_SOCKET)
        FD_SET(link, &ready);
    errors = ready;
    t.tv_sec = timeout / 1000;
    t.tv_usec = (timeout % 1000) * 1000;
    result = select(0, writing ? NULL : &ready, writing ? &ready : NULL, &errors, &t);
    if (result < 0 || errors.fd_count)
        return -1;
    return result && link != INVALID_SOCKET && FD_ISSET(link, &ready) ? 2 : result;
}

int CastConnect(SOCKET socket, const struct sockaddr_in *address)
{
    u_long nonblocking = 1;
    DWORD start = GetTickCount();
    if (ioctlsocket(socket, FIONBIO, &nonblocking))
        return 0;
    if (connect(socket, (const struct sockaddr *)address, sizeof(*address)))
    {
        int result;
        if (WSAGetLastError() != WSAEWOULDBLOCK)
            return 0;
        do
        {
            if (CastCanceled() || GetTickCount() - start >= 10000)
                return 0;
            result = Wait(socket, 100, 1, INVALID_SOCKET);
        } while (!result);
        if (result < 0)
            return 0;
    }
    nonblocking = 0;
    return !ioctlsocket(socket, FIONBIO, &nonblocking);
}

int CastWrite(SOCKET socket, const uint8_t *data, size_t length)
{
    while (length)
    {
        int n = send(socket, (const char *)data, (int)length, 0);
        if (n <= 0)
            return 0;
        data += n;
        length -= n;
    }
    return 1;
}

int CastControl(void *context, const uint8_t *data, size_t length)
{
    TRANSPORT *t = context;
    return CastWrite(t->control, data, length);
}

int CastReceiveStop(SOCKET link)
{
    uint8_t packet[1024];
    unsigned used = 0, needed = 4;
    DWORD start = GetTickCount();
    /* Stop sending immediately, including while a split message arrives.
     * The connection identifies the peer. No TLV controls a destination. */
    while (used < needed)
    {
        int n;
        if (GetTickCount() - start > 1000 || Wait(link, 1000, 0, INVALID_SOCKET) != 1)
            return 0;
        n = recv(link, (char *)packet + used, needed - used, 0);
        if (n <= 0)
            return 0;
        used += n;
        if (used == 4)
        {
            needed = packet[0] * 256 + packet[1];
            if (needed < 4 || needed > sizeof(packet) || packet[2] != 1 || packet[3] != 2)
                return 0;
        }
    }
    return 1;
}

static int Media(void *context, const uint8_t *data, size_t length)
{
    TRANSPORT *t = context;
    if (!length || length > 1328 || sendto(t->media, (const char *)data, (int)length, 0,
        (const struct sockaddr *)&t->peer, sizeof(t->peer)) != (int)length)
        return 0;
    ++t->packets;
    return 1;
}

/* Bind to the interface used to reach this receiver. With an existing
 * group there is no outbound TCP connection to query for its address. */
DWORD CastInterface(DWORD peer)
{
    DWORD index, size = 0, address = 0, i;
    MIB_IPADDRTABLE *table;
    if (GetBestInterface(peer, &index) != NO_ERROR ||
        GetIpAddrTable(NULL, &size, FALSE) != ERROR_INSUFFICIENT_BUFFER)
        return 0;
    table = malloc(size);
    if (!table)
        return 0;
    if (GetIpAddrTable(table, &size, FALSE) == NO_ERROR)
    {
        for (i = 0; i < table->dwNumEntries; ++i)
        {
            MIB_IPADDRROW *row = &table->table[i];
            if (row->dwIndex == index && row->dwAddr && !((peer ^ row->dwAddr) & row->dwMask))
            {
                address = row->dwAddr;
                break;
            }
        }
    }
    free(table);
    return address;
}

SOCKET CastAccept(SOCKET listener, TRANSPORT *t, SOCKET discover)
{
    DWORD start = GetTickCount();
    while (!CastCanceled() && GetTickCount() - start < 30000)
    {
        struct sockaddr_in remote;
        int len = sizeof(remote);
        SOCKET client;
        int result = Wait(listener, 100, 0, t->link);
        if (discover != INVALID_SOCKET)
            CastAnswer(discover, t->peer.sin_addr.s_addr);
        if (result == 2)
        {
            t->remoteStop = CastReceiveStop(t->link);
            break;
        }
        if (result < 0)
            break;
        if (!result)
            continue;
        client = accept(listener, (struct sockaddr *)&remote, &len);
        if (client == INVALID_SOCKET)
            break;
        if (remote.sin_family == AF_INET && remote.sin_addr.s_addr == t->peer.sin_addr.s_addr)
            return client;
        closesocket(client);
    }
    return INVALID_SOCKET;
}

static int Project(TRANSPORT *transport, WFD *w, uint32_t ssrc, unsigned duration)
{
    CAST_MUX mux = {Media, transport, ssrc, (uint16_t)ssrc, 0, 0, 0, 0, 0};
    CAST_ENCODER *enc = CastCreateEncoder();
    uint8_t *buffer = malloc(WFD_WIDTH * WFD_HEIGHT * 3 / 2 + 15);
    uint8_t *yuv;
    CAST_AUDIO *audio = NULL;
    CAST_PROTECTION *protection = w->provider;
    unsigned frames = 0, blocks = 0, audioTime = 0;
    DWORD started = GetTickCount(), last = started, keepalive = started, next = 0;
    int result = 0, streaming = 0;
    if (!buffer || !enc)
        goto out;
    yuv = (uint8_t *)(((uintptr_t)buffer + 15) & ~(uintptr_t)15);
    while (!w->done)
    {
        DWORD now = GetTickCount(), elapsed = now - started;
        int ready;
        if (CastCanceled() || (streaming && elapsed >= duration))
        {
            if (!w->stopping)
            {
                if (!WfdStop(w))
                    break;
                last = now;
            }
        }
        if (w->stopping && now - last >= 1500)
            break;
        if (now - last >= 30000 || (!streaming && elapsed >= 30000))
        {
            puts("Timed out waiting for the Wi-Fi Display receiver.");
            goto out;
        }
        if (w->setup && !w->pending && !w->stopping && now - keepalive >= 15000)
        {
            if (!WfdKeepalive(w))
                goto out;
            keepalive = now;
        }
        if (!w->playing && audio)
        {
            CastAudioClose(audio);
            audio = NULL;
        }
        if (w->playing && !w->stopping)
        {
            if (!streaming)
            {
                started = now;
                elapsed = 0;
                streaming = 1;
                transport->peer.sin_port = htons(w->clientPort);
                puts("Sending desktop via Wi-Fi Display. Press Ctrl+C to stop.");
            }
            if (w->audio && !audio)
            {
                audio = CastAudioOpen();
                if (!audio)
                    goto out;
                mux.audio = 1;
                audioTime = elapsed;
            }
            if (audio)
            {
                int n;
                const int16_t *samples;
                while ((n = CastAudioRead(audio, &samples)) > 0)
                {
                    if (elapsed > audioTime + 350)
                        audioTime = elapsed;
                    if (protection ?
                        !protection->api.Send(protection->session, TRUE, TRUE, samples, 1920,
                                              audioTime * 90, Media, transport) :
                        !CastMuxAudio(&mux, samples, audioTime * 90))
                        goto out;
                    ++blocks;
                    audioTime += 10;
                    if (audioTime >= elapsed)
                        break;
                }
                if (n < 0)
                    goto out;
            }
            if (elapsed >= next)
            {
                uint8_t *data;
                int length;
                if (!CastCapture(yuv, WFD_WIDTH, WFD_HEIGHT))
                    goto out;
                length = CastEncode(enc, yuv, w->idr, &data);
                if (length <= 0 || (protection ?
                    !protection->api.Send(protection->session, FALSE, w->audio, data, length,
                                          elapsed * 90, Media, transport) :
                    !CastMux(&mux, data, (size_t)length, elapsed * 90)))
                    goto out;
                w->idr = 0;
                ++frames;
                /* Skip missed display periods instead of sending a burst. */
                next = ((elapsed * 60 / 1000 + 1) * 1000 + 59) / 60;
            }
        }
        /* Capture and encoding may have used most of this period. */
        elapsed = GetTickCount() - started;
        ready = Wait(transport->control, w->playing && !w->stopping ?
                     (next > elapsed ? next - elapsed : 0) : 100, 0, transport->link);
        if (ready < 0)
            goto out;
        if (ready == 2)
        {
            transport->remoteStop = CastReceiveStop(transport->link);
            if (!transport->remoteStop)
                goto out;
            break;
        }
        if (ready)
        {
            uint8_t packet[2048];
            int length = recv(transport->control, (char *)packet, sizeof(packet), 0);
            if (length <= 0)
            {
                if (w->stopping)
                    break;
                goto out;
            }
            if (!WfdInput(w, packet, length))
            {
                printf("Invalid or unsupported Wi-Fi Display exchange at CSeq %u.\n", w->cseq);
                goto out;
            }
            if (!w->stopping && !w->pending)
                last = GetTickCount();
        }
    }
    result = frames != 0 && (!w->audio || blocks != 0);
out:
    CastAudioClose(audio);
    if (w->audio)
        printf("Sent %u stereo audio blocks.\n", blocks);
    printf("Sent %u Wi-Fi Display frames in %u packets.\n", frames, transport->packets);
    free(buffer);
    CastFreeEncoder(enc);
    return result;
}

int CastDisplay(const char *address, unsigned duration, int infrastructure, unsigned flags)
{
    TRANSPORT transport;
    CAST_PROTECTION protection = {0};
    struct sockaddr_in local;
    SOCKET link = INVALID_SOCKET, listener = INVALID_SOCKET;
    int size = sizeof(local), result = 0;
    WSADATA ws;
    WFD *w = NULL;
    UUID id;
    RPC_STATUS status;
    DWORD timeout = 3000;
    const char *stage = "selecting receiver";
    char localIp[16];

    if (WSAStartup(MAKEWORD(2, 2), &ws))
        return 0;
    memset(&transport, 0, sizeof(transport));
    transport.control = transport.media = transport.link = INVALID_SOCKET;
    if ((flags & CAST_HDCP) && !CastLoadProtection(&protection, 0))
    {
        stage = NULL;
        goto out;
    }
    transport.peer.sin_family = AF_INET;
    transport.peer.sin_addr.s_addr = inet_addr(address);
    transport.peer.sin_port = htons(MICE_PORT);
    if (!transport.peer.sin_addr.s_addr || ntohl(transport.peer.sin_addr.s_addr) >= 0xe0000000U ||
        strcmp(address, inet_ntoa(transport.peer.sin_addr)))
        goto out;
    status = UuidCreate(&id);
    if (status != RPC_S_OK && status != RPC_S_UUID_LOCAL_ONLY)
        goto out;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    if (infrastructure)
    {
        stage = "connecting to the infrastructure receiver on TCP 7250";
        link = socket(AF_INET, SOCK_STREAM, 0);
        if (link == INVALID_SOCKET || !CastConnect(link, &transport.peer) ||
            getsockname(link, (struct sockaddr *)&local, &size) || !local.sin_addr.s_addr)
            goto out;
    }
    else
    {
        stage = "selecting the connected Wi-Fi Display interface";
        local.sin_addr.s_addr = CastInterface(transport.peer.sin_addr.s_addr);
        if (!local.sin_addr.s_addr)
            goto out;
    }
    stage = "opening the RTSP listener on TCP 7236";
    local.sin_port = htons(RTSP_PORT);
    listener = socket(AF_INET, SOCK_STREAM, 0);
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&local, sizeof(local)) || listen(listener, 1))
        goto out;
    if (infrastructure)
    {
        uint8_t request[64];
        size_t length = WfdInfrastructureMessage(request, (uint8_t *)&id, 0);
        stage = "sending Source Ready";
        setsockopt(link, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
        if (!CastWrite(link, request, length))
            goto out;
        transport.link = link;
    }
    stage = "waiting for the receiver's RTSP connection";
    printf("Waiting on TCP 7236 for %s.\n", address);
    transport.control = CastAccept(listener, &transport, INVALID_SOCKET);
    if (transport.control == INVALID_SOCKET)
        goto out;
    closesocket(listener);
    listener = INVALID_SOCKET;
    stage = "opening the RTP socket";
    strcpy(localIp, inet_ntoa(local.sin_addr));
    local.sin_port = 0;
    transport.media = socket(AF_INET, SOCK_DGRAM, 0);
    if (transport.media == INVALID_SOCKET ||
        bind(transport.media, (struct sockaddr *)&local, sizeof(local)) ||
        getsockname(transport.media, (struct sockaddr *)&local, &size))
        goto out;
    setsockopt(transport.control, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
    stage = "negotiating or streaming Wi-Fi Display video";
    w = malloc(sizeof(*w));
    if (w && WfdStart(w, localIp, ntohs(local.sin_port), id.Data1 | 1, CastControl, &transport))
    {
        if (flags & CAST_HDCP)
        {
            protection.session = protection.api.Open(FALSE, local.sin_addr.s_addr,
                                                     transport.peer.sin_addr.s_addr, &protection.port);
            if (!protection.session)
                goto out;
            w->authenticate = CastAuthenticate;
            w->provider = &protection;
        }
        w->audio = !!(flags & CAST_SOUND);
        result = Project(&transport, w, id.Data2 | ((uint32_t)id.Data3 << 16), duration);
    }
out:
    CastUnloadProtection(&protection);
    if (transport.link != INVALID_SOCKET && !transport.remoteStop)
    {
        uint8_t stop[64];
        size_t length = WfdInfrastructureMessage(stop, (uint8_t *)&id, 1);
        CastWrite(link, stop, length);
    }
    if (!result && !CastCanceled() && stage)
        printf("Failed while %s.\n", stage);
    if (transport.control != INVALID_SOCKET)
        closesocket(transport.control);
    if (listener != INVALID_SOCKET)
        closesocket(listener);
    if (link != INVALID_SOCKET)
        closesocket(link);
    if (transport.media != INVALID_SOCKET)
        closesocket(transport.media);
    free(w);
    WSACleanup();
    return result;
}
