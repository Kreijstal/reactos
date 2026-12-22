/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "rtsp.h"
#include "mdns.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define URL "rtsp://192.0.2.1/wfd1.0/streamid=0"
#define SESSION "Session: 1234ABCD\r\n"
#define OK(seq) "RTSP/1.0 200 OK\r\nCSeq: " #seq "\r\n\r\n"
#define M2 "OPTIONS * RTSP/1.0\r\nCSeq: 13\r\nRequire: org.wfa.wfd1.0\r\n\r\n"
#define CBP "01 01 00000001 00000000 00000000 00 0000 0000 00 none none"
#define CHP "02 10 00000001 00000000 00000000 00 0000 0000 00 0780 0438"
#define SETUP(port) "SETUP " URL " RTSP/1.0\r\nCSeq: 14\r\nTransport: RTP/AVP/UDP;unicast;client_port=" #port "\r\n\r\n"
#define METHOD(method,seq) #method " " URL " RTSP/1.0\r\nCSeq: " #seq "\r\n" SESSION "\r\n"

static char last[1600];

static int Collect(void *context, const uint8_t *input, size_t length)
{
    assert(context == last && length < sizeof(last));
    memcpy(last, input, length);
    last[length] = 0;
    return 1;
}

static int Feed(WFD *w, const char *input)
{
    return WfdInput(w, (const uint8_t *)input, strlen(input));
}

static void Start(WFD *w)
{
    assert(WfdStart(w, "192.0.2.1", 5000, 0x1234abcd, Collect, last));
    assert(strstr(last, "OPTIONS * RTSP/1.0") && strstr(last, "CSeq: 1"));
}

static int Capabilities(WFD *w, const char *formats, const char *port)
{
    char message[1024], body[512];
    int i, n;
    Start(w);
    assert(Feed(w, M2 OK(1)));
    assert(strstr(last, "GET_PARAMETER") && strstr(last, "wfd_video_formats"));
    n = snprintf(body, sizeof(body), "wfd_video_formats: 00 00 %s\r\n"
                 "wfd_client_rtp_ports: RTP/AVP/UDP;unicast %s 0 mode=play\r\n"
                 "wfd_content_protection: none\r\n", formats, port);
    assert(n > 0 && (size_t)n < sizeof(body));
    n = snprintf(message, sizeof(message), "RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Length: %d\r\n\r\n%s", n, body);
    /* Split every field, including the final CRLF and body. */
    for (i = 0; i < n; ++i)
        if (!WfdInput(w, (const uint8_t *)message + i, 1))
            return 0;
    assert(strstr(last, URL) && strstr(last, CBP) && !strstr(last, "wfd_audio_codecs"));
    assert(Feed(w, OK(3)) && strstr(last, "wfd_trigger_method: SETUP"));
    return Feed(w, OK(4));
}

typedef struct
{
    uint8_t bytes[4096];
    size_t used;
} PIPE;

static int Enqueue(void *context, const uint8_t *input, size_t length)
{
    PIPE *pipe = context;
    assert(length <= sizeof(pipe->bytes) - pipe->used);
    memcpy(pipe->bytes + pipe->used, input, length);
    pipe->used += length;
    return 1;
}

static void Exchange(WFD *a, WFD *b, PIPE *out, PIPE *in)
{
    unsigned n = 0;
    while (out->used || in->used)
    {
        assert(n++ < 15);
        assert(WfdInput(b, out->bytes, out->used));
        out->used = 0;
        assert(WfdInput(a, in->bytes, in->used));
        in->used = 0;
    }
}

/* Only check the control protocol. No protected payloads or keys. */
static int Called(void *context, uint16_t port)
{
    unsigned *calls = context;
    assert(port == 10240);
    ++*calls;
    return 1;
}

static int Refuse(void *context, uint16_t port)
{
    assert(!context && port == 10240);
    return 0;
}

static void RequireProtection(void)
{
    static const char *bad[] = {
        "", "none", "HDCP2.0 port=10240", "HDCP2.1 port=80", "HDCP2.1 port=65536",
        "HDCP2.1 port=10240 extra", "HDCP2.1 port=10240\r\nwfd_content_protection: none",
        "HDCP2.1 port=10240"
    };
    unsigned i;
    for (i = 0; i < sizeof(bad) / sizeof(*bad); ++i)
    {
        WFD src;
        char reply[1024], body[512];
        Start(&src);
        src.authenticate = Refuse;
        assert(Feed(&src, M2 OK(1)));
        snprintf(body, sizeof(body), "wfd_video_formats: 00 00 " CBP "\r\n"
                 "wfd_client_rtp_ports: RTP/AVP/UDP;unicast 18546 0 mode=play\r\n%s%s%s",
                 *bad[i] ? "wfd_content_protection: " : "", bad[i], *bad[i] ? "\r\n" : "");
        snprintf(reply, sizeof(reply), "RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Length: %u\r\n\r\n%s",
                 (unsigned)strlen(body), body);
        assert(!Feed(&src, reply) && !src.setup && !src.playing && !src.clientPort);
    }
    puts("PASS missing, invalid, duplicate and unauthenticated HDCP responses refused");
}

static void RoundTrip(int protectedSession)
{
    WFD src, sink;
    unsigned calls = 0;
    PIPE out = {{0},0}, in = {{0},0};
    uint8_t data[MDNS_MAX], ip[] = {192,0,2,17};
    char name[64];
    size_t i, n = DisplayQuery(data);
    assert(DisplayQuestion(data, n));
    n = DisplayAnswer(data, "Desk", "00112233-4455-6677-8899-aabbccddeeff", ip, 5);
    assert(n && DisplayName(data, n, name) && !strcmp(name, "Desk"));
    for (i = 0; i < n; ++i)
        assert(!DisplayName(data, i, name));
    data[12] = 0xc0;
    data[13] = 12;
    assert(!DisplayName(data, n, name));
    assert(WfdStart(&src, "192.0.2.1", 5000, 0x1234abcd, Enqueue, &out));
    src.audio = 1;
    assert(WfdSink(&sink, 18546, 1, Enqueue, &in));
    if (protectedSession)
    {
        src.authenticate = sink.authenticate = Called;
        src.provider = sink.provider = &calls;
        sink.protectionPort = 10240;
    }
    Exchange(&src, &sink, &out, &in);
    assert(src.playing && sink.playing && sink.audio && sink.serverPort == 5000);
    assert(calls == (protectedSession ? 2 : 0));
    src.idr = 0;
    assert(WfdRequestKeyFrame(&sink) && !WfdRequestKeyFrame(&sink));
    Exchange(&src, &sink, &out, &in);
    assert(src.idr);
    assert(WfdKeepalive(&src));
    Exchange(&src, &sink, &out, &in);
    assert(WfdStop(&src));
    Exchange(&src, &sink, &out, &in);
    assert(src.done && sink.done);
    puts("PASS mDNS and two-way source/sink negotiation with 48 kHz stereo");
}

int main(void)
{
    WFD w;
    RoundTrip(0);
    RoundTrip(1);
    RequireProtection();
    uint8_t id[16] = {1, 2, 3}, request[64];
    size_t n = WfdInfrastructureMessage(request, id, 0);
    assert(n == 47 && !request[0] && request[1] == n && request[2] == 1 && request[3] == 1);
    assert(request[6] == 16 && request[7] == 255 && request[8] == 254);
    assert(request[23] == 2 && request[26] * 256 + request[27] == 7236);
    assert(request[28] == 3 && request[30] == 16 && !memcmp(request + 31, id, 16));
    n = WfdInfrastructureMessage(request, id, 1);
    assert(n == 42 && request[1] == n && request[3] == 2);
    assert(request[23] == 3 && request[25] == 16 && !memcmp(request + 26, id, 16));

    Start(&w);
    assert(Feed(&w, OK(1) M2) && strstr(last, "GET_PARAMETER"));
    assert(!Feed(&w, OK(1)));
    Start(&w);
    assert(!Feed(&w, METHOD(PLAY,42)));
    Start(&w);
    assert(!Feed(&w, "RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 1\r\ncontent-length: 0\r\n\r\nx"));
    Start(&w);
    assert(!Feed(&w, "RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 16384\r\n\r\n"));
    Start(&w);
    assert(!WfdInput(&w, (const uint8_t *)"x\0y", 3));
    Start(&w);
    assert(!Feed(&w, "RTSP/1.0 403 Forbidden\r\nCSeq: 1\r\n\r\n"));
    assert(!Capabilities(&w, CHP, "1028"));
    assert(!Capabilities(&w, "01 01 00000001 0", "1028"));
    assert(!Capabilities(&w, CBP, "65536"));
    assert(!Capabilities(&w, CBP, "22"));
    assert(Capabilities(&w, CBP, "1028"));
    assert(!Feed(&w, SETUP(1029)));
    assert(Capabilities(&w, CHP ", " CBP, "1028"));
    assert(Feed(&w, SETUP(1028)) && w.setup && !w.playing);
    assert(strstr(last, "client_port=1028;server_port=5000") && strstr(last, "1234ABCD;timeout=30"));
    assert(!Feed(&w, "PLAY " URL " RTSP/1.0\r\nCSeq: 15\r\nSession: 1234ABCE\r\n\r\n"));
    assert(Capabilities(&w, CBP, "1028"));
    assert(Feed(&w, SETUP(1028) METHOD(PLAY,15)) && w.playing && w.idr);
    w.idr = 0;
    assert(Feed(&w, "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 16\r\n"
                SESSION "Content-length: 17\r\n\r\nwfd_idr_request\r\n") && w.idr);
    assert(Feed(&w, METHOD(PAUSE,17)) && !w.playing);
    assert(WfdKeepalive(&w) && !WfdKeepalive(&w));
    assert(Feed(&w, OK(5) METHOD(PLAY,18)) && w.playing);
    assert(WfdStop(&w) && strstr(last, "wfd_trigger_method: TEARDOWN"));
    assert(Feed(&w, OK(6) METHOD(TEARDOWN,19)) && w.done && !w.playing);
    puts("PASS Source Ready, RTSP negotiation, controls, stream framing and invalid input");
    return 0;
}
