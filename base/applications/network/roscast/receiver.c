/* SPDX-License-Identifier: GPL-3.0-or-later
 * One peer, one projection. Never connect to a third party named in RTSP.
 */
#include "net.h"
#include "hdcp.h"
#include "demux.h"
#include <mmsystem.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AUDIO_SLOTS 32
#define QUEUE_SIZE 2048

typedef struct
{
    unsigned length;
    DWORD received;
    uint8_t bytes[1328];
} DATAGRAM;

typedef struct
{
    SOCKET socket;
    DWORD peer;
    volatile LONG stopping, head, tail, failed;
    unsigned discarded;
    DATAGRAM packet[QUEUE_SIZE];
} RECEIVE_QUEUE;

/* Keep the socket drained during a slow paint, H.264 keyframe or
 * waveOut call. Only this worker advances head. The player owns tail. */
static DWORD WINAPI Drain(void *context)
{
    RECEIVE_QUEUE *q = context;
    while (!InterlockedCompareExchange(&q->stopping, 0, 0))
    {
        struct sockaddr_in from;
        int size = sizeof(from), n;
        LONG head = q->head;
        DATAGRAM *p = &q->packet[head];
        n = recvfrom(q->socket, (char *)p->bytes, sizeof(p->bytes), 0, (struct sockaddr *)&from, &size);
        if (n < 0 && WSAGetLastError() == WSAEWOULDBLOCK)
        {
            fd_set r;
            struct timeval timeout = {0, 50000};
            FD_ZERO(&r);
            FD_SET(q->socket, &r);
            if (select(0, &r, NULL, NULL, &timeout) >= 0)
                continue;
        }
        if (n < 0)
        {
            InterlockedExchange(&q->failed, WSAGetLastError());
            return 1;
        }
        if (n < 12 || from.sin_addr.s_addr != q->peer)
            continue;
        p->length = n;
        p->received = GetTickCount();
        head = (head + 1) % QUEUE_SIZE;
        if (head == InterlockedCompareExchange(&q->tail, 0, 0))
            ++q->discarded;
        else
            InterlockedExchange(&q->head, head);
    }
    return 0;
}

static uint16_t Sequence(const DATAGRAM *p)
{
    return (uint16_t)(p->bytes[2] * 256 + p->bytes[3]);
}

/* The producer never writes between tail and the published head. Allow
 * up to 30 ms of skew within this short window, including at wraparound. */
static DATAGRAM *NextPacket(RECEIVE_QUEUE *q, int first, uint16_t expected, int flush)
{
    LONG tail = q->tail, head = InterlockedCompareExchange(&q->head, 0, 0);
    LONG count = (head + QUEUE_SIZE - tail) % QUEUE_SIZE, i, best = tail;
    DATAGRAM *p = &q->packet[tail];
    if (!count)
        return NULL;
    if (!first && Sequence(p) == expected)
        return p;
    for (i = 1; i < count && i < 32; ++i)
    {
        LONG slot = (tail + i) % QUEUE_SIZE;
        if ((int16_t)(Sequence(&q->packet[slot]) - Sequence(&q->packet[best])) < 0)
            best = slot;
    }
    if (!flush && count < 32 && (first || (int16_t)(Sequence(&q->packet[best]) - expected) > 0) &&
        GetTickCount() - p->received < 30)
        return NULL;
    if (best != tail)
    {
        DATAGRAM tmp = *p;
        *p = q->packet[best];
        q->packet[best] = tmp;
    }
    return p;
}

typedef struct
{
    HWND window;
    const uint32_t *image;
    HWAVEOUT sound;
    WAVEHDR headers[AUDIO_SLOTS];
    int16_t samples[AUDIO_SLOTS][960];
    unsigned frames, paints, played, dropped;
    int stop;
} VIEW;

static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp)
{
    VIEW *view = (VIEW *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_CREATE)
    {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW *)lp)->lpCreateParams);
        return 0;
    }
    if (message == WM_CLOSE && view)
    {
        view->stop = 1;
        return 0;
    }
    if (message == WM_PAINT && view)
    {
        PAINTSTRUCT ps;
        RECT rect;
        HDC dc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &rect);
        if (view->image)
        {
            BITMAPINFO info = {0};
            int w = rect.right, h = rect.bottom;
            info.bmiHeader.biSize = sizeof(info.bmiHeader);
            info.bmiHeader.biWidth = WFD_WIDTH;
            info.bmiHeader.biHeight = -WFD_HEIGHT;
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            if (w * 3 > h * 4)
                w = h * 4 / 3;
            else
                h = w * 3 / 4;
            int rows = StretchDIBits(dc, (rect.right - w) / 2, (rect.bottom - h) / 2, w, h,
                                     0, 0, WFD_WIDTH, WFD_HEIGHT, view->image, &info, DIB_RGB_COLORS, SRCCOPY);
            if (rows > 0)
                ++view->paints;
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

static int Picture(void *context, const uint32_t *pixels)
{
    VIEW *view = context;
    view->image = pixels;
    ++view->frames;
    InvalidateRect(view->window, NULL, FALSE);
    UpdateWindow(view->window);
    return 1;
}

static int Playback(void *context, const int16_t *samples)
{
    VIEW *view = context;
    unsigned slot = view->played % AUDIO_SLOTS;
    WAVEHDR *header = &view->headers[slot];
    if (!view->sound)
    {
        WAVEFORMATEX fmt = {WAVE_FORMAT_PCM, 2, 48000, 192000, 4, 16, 0};
        if (waveOutOpen(&view->sound, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL))
        {
            puts("Unable to open the stereo playback device.");
            return 0;
        }
    }
    if (header->dwFlags & WHDR_INQUEUE)
    {
        ++view->dropped;
        return 1;
    }
    if (!(header->dwFlags & WHDR_PREPARED))
    {
        header->lpData = (LPSTR)view->samples[slot];
        header->dwBufferLength = sizeof(view->samples[slot]);
        if (waveOutPrepareHeader(view->sound, header, sizeof(*header)))
            return 0;
    }
    memcpy(view->samples[slot], samples, sizeof(view->samples[slot]));
    if (waveOutWrite(view->sound, header, sizeof(*header)))
        return 0;
    ++view->played;
    return 1;
}

static void CloseView(VIEW *view)
{
    if (view->sound)
    {
        unsigned i;
        waveOutReset(view->sound);
        for (i = 0; i < AUDIO_SLOTS; ++i)
            if (view->headers[i].dwFlags & WHDR_PREPARED)
                waveOutUnprepareHeader(view->sound, &view->headers[i], sizeof(WAVEHDR));
        waveOutClose(view->sound);
    }
    if (view->window)
        DestroyWindow(view->window);
}

static int Show(TRANSPORT *t, WFD *w, VIEW *view, unsigned duration)
{
    WNDCLASSW cls = {0};
    CAST_DECODER *decoder = NULL;
    CAST_PROTECTION *protection = w->provider;
    DWORD start = GetTickCount(), last = start, stopping = 0;
    int result = 0;
    unsigned packets = 0, missing = 0;
    uint16_t expected = 0;
    HANDLE worker = NULL;
    u_long nonblocking = 1;
    DWORD keyframe = 0;
    RECEIVE_QUEUE *q;
    cls.hInstance = GetModuleHandleW(NULL);
    cls.lpfnWndProc = WindowProc;
    cls.lpszClassName = L"RoscastView";
    cls.hbrBackground = GetStockObject(BLACK_BRUSH);
    cls.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512));
    if (!RegisterClassW(&cls))
        return 0;
    view->window = CreateWindowW(cls.lpszClassName, L"ReactOS Wi-Fi Display", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 CW_USEDEFAULT, CW_USEDEFAULT, 656, 520, NULL, NULL, cls.hInstance, view);
    if (!view->window)
        return 0;
    q = calloc(1, sizeof(*q));
    if (!q)
        return 0;
    q->socket = t->media;
    q->peer = t->peer.sin_addr.s_addr;
    if (ioctlsocket(q->socket, FIONBIO, &nonblocking) ||
        !(worker = CreateThread(NULL, 0, Drain, q, 0, NULL)))
        goto out;
    while (!w->done)
    {
        MSG msg;
        fd_set read;
        struct timeval timeout = {0, 0};
        uint8_t packet[2048];
        int n;
        DWORD now = GetTickCount();
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (CastCanceled() || view->stop || now - start >= duration)
        {
            if (!w->stopping && !WfdStop(w))
                break;
        }
        if (w->stopping)
        {
            if (!stopping)
                stopping = now;
            if (now - stopping > 1500)
                break;
        }
        if (now - last > 30000)
            goto out;
        FD_ZERO(&read);
        FD_SET(t->control, &read);
        if (t->link != INVALID_SOCKET)
            FD_SET(t->link, &read);
        n = select(0, &read, NULL, NULL, &timeout);
        if (n < 0)
            goto out;
        if (q->failed)
            goto out;
        if (t->link != INVALID_SOCKET && FD_ISSET(t->link, &read))
        {
            t->remoteStop = CastReceiveStop(t->link);
            if (!t->remoteStop && !w->stopping)
                goto out;
            break;
        }
        if (FD_ISSET(t->control, &read))
        {
            n = recv(t->control, (char *)packet, sizeof(packet), 0);
            if (n <= 0 && w->stopping)
                break;
            if (n <= 0 || !WfdInput(w, packet, n))
                goto out;
            last = now;
        }
        if (w->playing && !protection && !decoder)
        {
            decoder = CastDecoder(Picture, w->audio ? Playback : NULL, view);
            if (!decoder)
                goto out;
        }
        for (n = 0; (decoder || (w->playing && protection)) && n < 128; ++n)
        {
            DATAGRAM *p = NextPacket(q, !packets, expected, w->done);
            uint16_t seq;
            if (!p)
                break;
            seq = Sequence(p);
            if (packets && (int16_t)(seq - expected) < 0)
            {
                InterlockedExchange(&q->tail, (q->tail + 1) % QUEUE_SIZE);
                continue;
            }
            if (packets && (int16_t)(seq - expected) > 0)
            {
                missing += (uint16_t)(seq - expected);
                if (now - keyframe > 500 && WfdRequestKeyFrame(w))
                    keyframe = now;
            }
            expected = seq + 1;
            ++packets;
            if (protection)
            {
                unsigned frames = 0, blocks = 0;
                if (!protection->api.Receive(protection->session, view->window, w->audio,
                                             p->bytes, p->length, &frames, &blocks))
                    goto out;
                view->frames += frames;
                view->played += blocks;
            }
            else if (!CastReceive(decoder, p->bytes, p->length))
            {
                puts("Invalid or unsupported transport stream.");
                goto out;
            }
            InterlockedExchange(&q->tail, (q->tail + 1) % QUEUE_SIZE);
            last = now;
        }
        if (!n)
            Sleep(1);
    }
    result = protection ? view->frames != 0 : (decoder && CastFlush(decoder) && view->paints);
out:
    if (worker)
    {
        InterlockedExchange(&q->stopping, 1);
        WaitForSingleObject(worker, INFINITE);
        CloseHandle(worker);
    }
    if (q->failed)
        printf("Media receive error %ld.\n", q->failed);
    if (q->discarded)
        printf("Receive queue dropped %u packets.\n", q->discarded);
    if (q->head != q->tail)
        printf("RTP backlog at stop %u.\n", (unsigned)(q->head - q->tail + QUEUE_SIZE) % QUEUE_SIZE);
    free(q);
    printf("Received %u RTP packets, %u missing.\n", packets, missing);
    if (protection)
        printf("Presented %u protected frames.\n", view->frames);
    else
        printf("Decoded %u frames, %u window paints.\n", view->frames, view->paints);
    printf("Queued %u stereo blocks, dropped %u.\n", view->played, view->dropped);
    view->image = NULL;
    CastFreeDecoder(decoder);
    return result;
}

static int ReadReady(SOCKET link, uint8_t *source)
{
    uint8_t packet[1024];
    unsigned used = 0, size = 4;
    int port = 0, id = 0;
    DWORD start = GetTickCount();
    while (used < size)
    {
        struct timeval timeout = {1, 0};
        fd_set read;
        int n;
        FD_ZERO(&read);
        FD_SET(link, &read);
        if (GetTickCount() - start > 5000 || select(0, &read, NULL, NULL, &timeout) <= 0)
            return 0;
        n = recv(link, (char *)packet + used, size - used, 0);
        if (n <= 0)
            return 0;
        used += n;
        if (used == 4)
        {
            size = packet[0] * 256 + packet[1];
            if (size <= 4 || size > sizeof(packet) || packet[2] != 1 || packet[3] != 1)
                return 0;
        }
    }
    for (used = 4; used + 3 <= size;)
    {
        unsigned type = packet[used], len = packet[used+1] * 256 + packet[used+2];
        used += 3;
        if (len > size - used)
            return 0;
        if (type == 2)
        {
            if (port || len != 2 || packet[used] * 256 + packet[used+1] != RTSP_PORT)
                return 0;
            port = 1;
        }
        if (type == 3)
        {
            if (id || len != 16)
                return 0;
            memcpy(source, packet + used, 16);
            id = 1;
        }
        used += len;
    }
    return used == size && port && id;
}

int CastListen(const char *address, unsigned duration, int infrastructure, unsigned flags)
{
    TRANSPORT t;
    CAST_PROTECTION protection = {0};
    WSADATA ws;
    SOCKET listener = INVALID_SOCKET;
    WFD *w = NULL;
    VIEW *view = NULL;
    struct sockaddr_in local = {0};
    uint8_t source[16];
    DWORD timeout = 3000;
    int capacity = 1048576;
    int result = 0, ready = 0, reported = 0;
    if (WSAStartup(MAKEWORD(2, 2), &ws))
        return 0;
    memset(&t, 0, sizeof(t));
    t.control = t.media = t.link = INVALID_SOCKET;
    t.peer.sin_family = local.sin_family = AF_INET;
    t.peer.sin_addr.s_addr = inet_addr(address);
    t.peer.sin_port = htons(RTSP_PORT);
    if (!t.peer.sin_addr.s_addr || ntohl(t.peer.sin_addr.s_addr) >= 0xe0000000U ||
        strcmp(address, inet_ntoa(t.peer.sin_addr)))
        goto out;
    local.sin_addr.s_addr = CastInterface(t.peer.sin_addr.s_addr);
    if (!local.sin_addr.s_addr)
        goto out;
    if (flags & CAST_HDCP)
    {
        if (!CastLoadProtection(&protection, 1))
        {
            reported = 1;
            goto out;
        }
        protection.session = protection.api.Open(TRUE, local.sin_addr.s_addr,
                                                 t.peer.sin_addr.s_addr, &protection.port);
        if (!protection.session || protection.port < 1024)
            goto out;
    }
    if (infrastructure)
    {
        listener = socket(AF_INET, SOCK_STREAM, 0);
        local.sin_port = htons(MICE_PORT);
        if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr *)&local, sizeof(local)) || listen(listener, 1))
            goto out;
        printf("Waiting for Source Ready from %s.\n", address);
        {
            SOCKET mdns = CastAdvertise(local.sin_addr.s_addr);
            if (mdns == INVALID_SOCKET)
                puts("mDNS is unavailable. Use this receiver's IPv4 address.");
            t.link = CastAccept(listener, &t, mdns);
            if (mdns != INVALID_SOCKET)
                closesocket(mdns);
        }
        if (t.link == INVALID_SOCKET || !ReadReady(t.link, source))
            goto out;
        ready = 1;
        closesocket(listener);
        listener = INVALID_SOCKET;
    }
    t.media = socket(AF_INET, SOCK_DGRAM, 0);
    if (t.media != INVALID_SOCKET)
        setsockopt(t.media, SOL_SOCKET, SO_RCVBUF, (const char *)&capacity, sizeof(capacity));
    t.control = socket(AF_INET, SOCK_STREAM, 0);
    local.sin_port = htons(18546);
    if (t.media == INVALID_SOCKET || t.control == INVALID_SOCKET ||
        bind(t.media, (struct sockaddr *)&local, sizeof(local)) || !CastConnect(t.control, &t.peer))
        goto out;
    setsockopt(t.control, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
    w = calloc(1, sizeof(*w));
    view = calloc(1, sizeof(*view));
    if (w && view && WfdSink(w, ntohs(local.sin_port), flags & CAST_SOUND, CastControl, &t))
    {
        if (flags & CAST_HDCP)
        {
            w->authenticate = CastAuthenticate;
            w->provider = &protection;
            w->protectionPort = protection.port;
        }
        result = Show(&t, w, view, duration);
    }
out:
    CastUnloadProtection(&protection);
    if (ready && !t.remoteStop && (!w || !w->done))
    {
        uint8_t msg[64];
        size_t length = WfdInfrastructureMessage(msg, source, 1);
        CastWrite(t.link, msg, length);
    }
    if (view)
        CloseView(view);
    if (listener != INVALID_SOCKET)
        closesocket(listener);
    if (t.link != INVALID_SOCKET)
        closesocket(t.link);
    if (t.control != INVALID_SOCKET)
        closesocket(t.control);
    if (t.media != INVALID_SOCKET)
        closesocket(t.media);
    free(view);
    free(w);
    WSACleanup();
    if (!result && !CastCanceled() && !reported)
        puts("Wi-Fi Display receiver failed or received no complete pictures.");
    return result;
}
