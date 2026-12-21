/* SPDX-License-Identifier: GPL-3.0-or-later
 * Wi-Fi Display source and sink session control.
 */
#include "rtsp.h"
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define snprintf _snprintf
#define strncasecmp _strnicmp
#else
#include <strings.h>
#endif

enum { OPTIONS = 1, QUERY, CONFIGURE, TRIGGER, KEEPALIVE, STOP };

/* MS-MICE 2.2.1 and 2.2.2. Only Source Ready carries the RTSP port.
 * Both messages identify the same source with a UTF-16 name and UUID. */
size_t WfdInfrastructureMessage(uint8_t *packet, const uint8_t *sourceId, int stop)
{
    static const uint8_t prefix[] = {
        0,0,1,1, 0,0,16, 0xff,0xfe,'R',0,'e',0,'a',0,'c',0,'t',0,'O',0,'S',0
    };
    static const uint8_t port[] = {2,0,2,0x1c,0x44};
    size_t i = sizeof(prefix);
    memcpy(packet, prefix, sizeof(prefix));
    if (stop)
        packet[3] = 2;
    else
    {
        memcpy(packet + i, port, sizeof(port));
        i += sizeof(port);
    }
    packet[i++] = 3;
    packet[i++] = 0;
    packet[i++] = 16;
    memcpy(packet + i, sourceId, 16);
    packet[1] = (uint8_t)(i + 16);
    return packet[1];
}

static int Send(WFD *w, const char *method, const char *url, unsigned cseq,
                const char *headers, const char *body)
{
    char message[1536], content[100] = "";
    int n;
    if (body)
        snprintf(content, sizeof(content), "Content-Type: text/parameters\r\nContent-Length: %u\r\n",
                 (unsigned)strlen(body));
    if (method)
        n = snprintf(message, sizeof(message), "%s %s RTSP/1.0\r\nCSeq: %u\r\n%s%s\r\n%s",
                     method, url, cseq, headers, content, body ? body : "");
    else
        n = snprintf(message, sizeof(message), "RTSP/1.0 200 OK\r\nCSeq: %u\r\n%s%s\r\n%s",
                     cseq, headers, content, body ? body : "");
    return n > 0 && (size_t)n < sizeof(message) && w->send(w->context, (uint8_t *)message, (size_t)n);
}

static int Command(WFD *w, unsigned command, const char *body)
{
    const char *method = command == OPTIONS ? "OPTIONS" :
                         command == QUERY || command == KEEPALIVE ? "GET_PARAMETER" : "SET_PARAMETER";
    char headers[96] = "";
    if (w->pending)
        return 0;
    w->pending = command;
    if (command == OPTIONS)
        strcpy(headers, "Require: org.wfa.wfd1.0\r\n");
    else if (command == KEEPALIVE || command == STOP)
        snprintf(headers, sizeof(headers), "Session: %s\r\n", w->session);
    return Send(w, method, command == OPTIONS ? "*" : "rtsp://localhost/wfd1.0", ++w->cseq, headers, body);
}

int WfdStart(WFD *w, const char *localIp, uint16_t port, uint32_t session,
             CAST_SEND send, void *context)
{
    if (!port || !session || !send || !localIp || strlen(localIp) > 15)
        return 0;
    memset(w, 0, sizeof(*w));
    w->context = context;
    w->send = send;
    w->serverPort = port;
    snprintf(w->url, sizeof(w->url), "rtsp://%s/wfd1.0/streamid=0", localIp);
    snprintf(w->session, sizeof(w->session), "%08X", (unsigned)session);
    return Command(w, OPTIONS, NULL);
}

int WfdKeepalive(WFD *w)
{
    return w->setup && !w->stopping && !w->pending && Command(w, KEEPALIVE, "");
}

int WfdRequestKeyFrame(WFD *w)
{
    char session[80];
    if (!w->receiver || !w->playing || w->pending || w->stopping)
        return 0;
    snprintf(session, sizeof(session), "Session: %s\r\n", w->session);
    w->pending = KEEPALIVE;
    return Send(w, "SET_PARAMETER", "rtsp://localhost/wfd1.0", ++w->cseq, session, "wfd_idr_request\r\n");
}

int WfdStop(WFD *w)
{
    w->stopping = 1;
    if (w->receiver && w->setup)
    {
        char session[80];
        snprintf(session, sizeof(session), "Session: %s\r\n", w->session);
        w->pending = STOP;
        return Send(w, "TEARDOWN", w->url, ++w->cseq, session, NULL);
    }
    return w->setup && !w->pending && Command(w, STOP, "wfd_trigger_method: TEARDOWN\r\n");
}

/* Read a unique header/parameter from a complete, NUL-terminated block.
 * Reject duplicates, including conflicting Content-Length fields. */
static int Field(const char *text, const char *key, char *out, size_t size)
{
    size_t k = strlen(key);
    int found = 0;
    *out = 0;
    while (*text)
    {
        const char *end = strstr(text, "\r\n");
        const char *next = end ? end + 2 : text + strlen(text);
        if (!end)
            end = next;
        if ((size_t)(end - text) > k && text[k] == ':' && !strncasecmp(text, key, k))
        {
            text += k + 1;
            while (text < end && (*text == ' ' || *text == '\t'))
                ++text;
            while (text < end && (end[-1] == ' ' || end[-1] == '\t'))
                --end;
            if (found || (size_t)(end - text) >= size || text == end)
                return -1;
            memcpy(out, text, end - text);
            out[end - text] = 0;
            found = 1;
        }
        text = next;
    }
    return found;
}

static int Number(const char **cursor, unsigned max, unsigned *out)
{
    const char *p = *cursor;
    unsigned value = 0;
    if (*p < '0' || *p > '9')
        return 0;
    do
    {
        unsigned digit = *p++ - '0';
        if (value > (max - digit) / 10)
            return 0;
        value = value * 10 + digit;
    } while (*p >= '0' && *p <= '9');
    *out = value;
    *cursor = p;
    return 1;
}

static int Hex(const char **cursor, unsigned width, unsigned *value, int last)
{
    const char *p = *cursor;
    unsigned v = 0;
    while (*p == ' ')
        ++p;
    while (width--)
    {
        unsigned c = (unsigned char)*p++;
        if (c >= '0' && c <= '9')
            v = v * 16 + c - '0';
        else if ((c | 32) >= 'a' && (c | 32) <= 'f')
            v = v * 16 + (c | 32) - 'a' + 10;
        else
            return 0;
    }
    *value = v;
    *cursor = p;
    return last ? !*p || *p == ',' : *p == ' ';
}

static int Resolution(const char **cursor, unsigned minimum, int last)
{
    const char *p = *cursor;
    unsigned size;
    while (*p == ' ')
        ++p;
    if (strncmp(p, "none", 4))
        return Hex(cursor, 4, &size, last) && size >= minimum;
    *cursor = p + 4;
    return last ? !p[4] || p[4] == ',' : p[4] == ' ';
}

/* CEA bit 0 is 640x480p60. Require an actual CBP decoder entry instead
 * of interpreting the receiver's native mode as an H.264 capability. */
static int Video(const char *p)
{
    unsigned discard, profile, levels, cea;
    int supported = 0;
    if (!Hex(&p, 2, &discard, 0) || !Hex(&p, 2, &discard, 0))
        return 0;
    for (;;)
    {
        if (!Hex(&p, 2, &profile, 0) || !Hex(&p, 2, &levels, 0) || !Hex(&p, 8, &cea, 0) ||
            !Hex(&p, 8, &discard, 0) || !Hex(&p, 8, &discard, 0) || !Hex(&p, 2, &discard, 0) ||
            !Hex(&p, 4, &discard, 0) || !Hex(&p, 4, &discard, 0) || !Hex(&p, 2, &discard, 0) ||
            !Resolution(&p, WFD_WIDTH, 0) || !Resolution(&p, WFD_HEIGHT, 1))
            return 0;
        if ((profile & 1) && (levels & 31) && (cea & 1))
            supported = 1;
        if (!*p)
            return supported;
        ++p;
    }
}

static int Stereo(const char *body)
{
    char field[1024];
    const char *p = field;
    unsigned modes, latency;
    if (Field(body, "wfd_audio_codecs", field, sizeof(field)) != 1)
        return 0;
    do
    {
        while (*p == ' ')
            ++p;
        if (!strncmp(p, "LPCM ", 5))
        {
            p += 5;
            return Hex(&p, 8, &modes, 0) && Hex(&p, 2, &latency, 1) && (modes & 2);
        }
        p = strchr(p, ',');
        if (!p)
            return 0;
        ++p;
    } while (*p);
    return 0;
}

static int Configure(WFD *w, const char *body)
{
    static const char prefix[] = "RTP/AVP/UDP;unicast ";
    char formats[2048], ports[120], command[512];
    const char *p = ports + sizeof(prefix) - 1;
    unsigned port;
    if (Field(body, "wfd_video_formats", formats, sizeof(formats)) != 1 || !Video(formats) ||
        Field(body, "wfd_client_rtp_ports", ports, sizeof(ports)) != 1 ||
        strncmp(ports, prefix, sizeof(prefix) - 1) || !Number(&p, 65535, &port) ||
        port < 1024 || strcmp(p, " 0 mode=play"))
        return 0;
    if (w->audio && !Stereo(body))
        return 0;
    if (w->authenticate)
    {
        static const char hdcp[] = "HDCP2.1 port=";
        char capability[64];
        unsigned listener;
        p = capability + sizeof(hdcp) - 1;
        if (Field(body, "wfd_content_protection", capability, sizeof(capability)) != 1 ||
            strncmp(capability, hdcp, sizeof(hdcp) - 1) ||
            !Number(&p, 65535, &listener) || *p || listener < 1024 ||
            !w->authenticate(w->provider, (uint16_t)listener))
            return 0;
    }
    w->clientPort = (uint16_t)port;
    snprintf(command, sizeof(command),
             "wfd_video_formats: 00 00 01 01 00000001 00000000 00000000 00 0000 0000 00 none none\r\n"
             "%swfd_presentation_URL: %s none\r\n"
             "wfd_client_rtp_ports: RTP/AVP/UDP;unicast %u 0 mode=play\r\n",
             w->audio ? "wfd_audio_codecs: LPCM 00000002 00\r\n" : "", w->url, port);
    return Command(w, CONFIGURE, command);
}

static int QueryWhenReady(WFD *w)
{
    return !w->answered || !w->options ||
           Command(w, QUERY, w->audio ?
                   "wfd_video_formats\r\nwfd_audio_codecs\r\nwfd_client_rtp_ports\r\nwfd_content_protection\r\n" :
                   "wfd_video_formats\r\nwfd_client_rtp_ports\r\nwfd_content_protection\r\n");
}

static int Response(WFD *w, unsigned seq, const char *body)
{
    unsigned command = w->pending;
    if (seq != w->cseq || !command)
        return 0;
    w->pending = 0;
    switch (command)
    {
        case OPTIONS:
            w->answered = 1;
            return QueryWhenReady(w);
        case QUERY:
            return Configure(w, body);
        case CONFIGURE:
            return Command(w, TRIGGER, "wfd_trigger_method: SETUP\r\n");
        case TRIGGER:
        case KEEPALIVE:
        case STOP:
            return 1;
        default:
            return 0;
    }
}

int WfdSink(WFD *w, uint16_t port, int audio, CAST_SEND send, void *context)
{
    if (port < 1024 || !send)
        return 0;
    memset(w, 0, sizeof(*w));
    w->clientPort = port;
    w->receiver = 1;
    w->allowAudio = audio;
    w->send = send;
    w->context = context;
    return 1;
}

static int SinkResponse(WFD *w, unsigned seq, const char *rest)
{
    char field[256], session[80], *end;
    const char *p;
    unsigned command = w->pending, port;
    if (seq != w->cseq || !command)
        return 0;
    w->pending = 0;
    if (command == OPTIONS)
    {
        w->answered = 1;
        return 1;
    }
    if (command == TRIGGER)
    {
        if (Field(rest, "Session", field, sizeof(field)) != 1)
            return 0;
        if ((end = strchr(field, ';')))
            *end = 0;
        if (!*field || strlen(field) >= sizeof(w->session) ||
            strspn(field, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.+") != strlen(field))
            return 0;
        strcpy(w->session, field);
        if (Field(rest, "Transport", field, sizeof(field)) != 1 ||
            !(p = strstr(field, ";client_port=")))
            return 0;
        p += sizeof(";client_port=") - 1;
        if (!Number(&p, 65535, &port) || port != w->clientPort || (*p && *p != ';'))
            return 0;
        if ((p = strstr(field, ";server_port=")))
        {
            p += sizeof(";server_port=") - 1;
            if (!Number(&p, 65535, &port) || !port || (*p && *p != ';'))
                return 0;
            w->serverPort = (uint16_t)port;
        }
        w->setup = 1;
        w->pending = CONFIGURE;
        snprintf(session, sizeof(session), "Session: %s\r\n", w->session);
        return Send(w, "PLAY", w->url, ++w->cseq, session, NULL);
    }
    if (command == CONFIGURE)
        w->playing = 1;
    else if (command == KEEPALIVE)
        return 1;
    else if (command == STOP)
    {
        w->playing = 0;
        w->done = 1;
    }
    else
        return 0;
    return 1;
}

static int SinkRequest(WFD *w, const char *method, const char *url, unsigned seq,
                       const char *rest, const char *body)
{
    char text[1024], field[256], *space;
    int audio;
    if (!strcmp(method, "OPTIONS"))
    {
        if (w->options || strcmp(url, "*"))
            return 0;
        w->options = 1;
        return Send(w, NULL, NULL, seq, "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n", NULL)
            && Command(w, OPTIONS, NULL);
    }
    if (!w->options || !w->answered)
        return 0;
    if (!strcmp(method, "GET_PARAMETER"))
    {
        char protection[48] = "none";
        if (w->setup && !*body)
            return Send(w, NULL, NULL, seq, "", NULL);
        if (w->configured || !strstr(body, "wfd_video_formats") || !strstr(body, "wfd_client_rtp_ports"))
            return 0;
        if (w->authenticate)
        {
            if (w->protectionPort < 1024 || !strstr(body, "wfd_content_protection"))
                return 0;
            snprintf(protection, sizeof(protection), "HDCP2.1 port=%u", w->protectionPort);
        }
        snprintf(text, sizeof(text),
                 "wfd_video_formats: 00 00 01 01 00000001 00000000 00000000 00 0000 0000 00 none none\r\n"
                 "%swfd_client_rtp_ports: RTP/AVP/UDP;unicast %u 0 mode=play\r\n"
                 "wfd_content_protection: %s\r\n",
                 strstr(body, "wfd_audio_codecs") ? (w->allowAudio ? "wfd_audio_codecs: LPCM 00000002 00\r\n" :
                 "wfd_audio_codecs: none\r\n") : "", w->clientPort, protection);
        return Send(w, NULL, NULL, seq, "", text);
    }
    if (strcmp(method, "SET_PARAMETER"))
        return 0;
    if (w->setup)
    {
        int present = Field(rest, "Session", field, sizeof(field));
        if (present < 0 || (present && strcmp(field, w->session)) ||
            strcmp(body, "wfd_trigger_method: TEARDOWN\r\n"))
            return 0;
        return Send(w, NULL, NULL, seq, "", NULL) && WfdStop(w);
    }
    if (w->configured)
    {
        if (w->pending || strcmp(body, "wfd_trigger_method: SETUP\r\n"))
            return 0;
        snprintf(text, sizeof(text), "Transport: RTP/AVP/UDP;unicast;client_port=%u\r\n", w->clientPort);
        w->pending = TRIGGER;
        return Send(w, NULL, NULL, seq, "", NULL) && Send(w, "SETUP", w->url, ++w->cseq, text, NULL);
    }
    snprintf(text, sizeof(text), "RTP/AVP/UDP;unicast %u 0 mode=play", w->clientPort);
    if (Field(body, "wfd_client_rtp_ports", field, sizeof(field)) != 1 || strcmp(text, field) ||
        Field(body, "wfd_video_formats", field, sizeof(field)) != 1 || !Video(field) ||
        Field(body, "wfd_content_protection", field, sizeof(field)) < 0 ||
        (*field && strcmp(field, w->authenticate ? "HDCP2.1" : "none")) ||
        (w->authenticate && !w->authenticate(w->provider, w->protectionPort)))
        return 0;
    audio = Field(body, "wfd_audio_codecs", field, sizeof(field));
    if (audio < 0 || (audio && (!w->allowAudio || strcmp(field, "LPCM 00000002 00"))))
        return 0;
    w->audio = audio;
    if (Field(body, "wfd_presentation_URL", field, sizeof(field)) != 1 ||
        strncmp(field, "rtsp://", 7) || !(space = strchr(field, ' ')) || strcmp(space, " none"))
        return 0;
    *space = 0;
    if (strlen(field) >= sizeof(w->url) ||
        strspn(field, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz.:/_=-") != strlen(field))
        return 0;
    /* This URI is echoed only on the already selected TCP connection. */
    strcpy(w->url, field);
    w->configured = 1;
    return Send(w, NULL, NULL, seq, "", NULL);
}

static int Process(WFD *w, char *message, const char *body)
{
    static const char transport[] = "RTP/AVP/UDP;unicast;client_port=";
    char field[256], headers[192];
    char *rest = strstr(message, "\r\n"), *method, *url;
    const char *p = field;
    unsigned seq, port;
    if (!rest)
        return 0;
    *rest = 0;
    rest += 2;
    if (Field(rest, "CSeq", field, sizeof(field)) != 1 || !Number(&p, 0x7fffffff, &seq) || *p)
        return 0;
    if (!strncmp(message, "RTSP/", 5))
        return !strcmp(message, "RTSP/1.0 200 OK") &&
               (w->receiver ? SinkResponse(w, seq, rest) : Response(w, seq, body));
    method = message;
    if (!(url = strchr(message, ' ')))
        return 0;
    *url++ = 0;
    if (!(message = strchr(url, ' ')) || strcmp(message, " RTSP/1.0"))
        return 0;
    *message = 0;
    if (w->receiver)
        return SinkRequest(w, method, url, seq, rest, body);
    if (!strcmp(method, "OPTIONS"))
    {
        if (strcmp(url, "*") || w->options || w->setup)
            return 0;
        w->options = 1;
        return Send(w, NULL, NULL, seq,
                    "Public: org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER\r\n", NULL) &&
               QueryWhenReady(w);
    }
    if (!strcmp(method, "SETUP"))
    {
        if (w->setup || w->cseq != 4 || w->pending || strcmp(url, w->url) ||
            Field(rest, "Transport", field, sizeof(field)) != 1 ||
            strncmp(field, transport, sizeof(transport) - 1))
            return 0;
        p = field + sizeof(transport) - 1;
        if (!Number(&p, 65535, &port) || port != w->clientPort || *p)
            return 0;
        w->setup = 1;
        snprintf(headers, sizeof(headers), "Session: %s;timeout=30\r\nTransport: %s%u;server_port=%u\r\n",
                 w->session, transport, port, w->serverPort);
    }
    else
    {
        int parameters = !strcmp(method, "GET_PARAMETER") || !strcmp(method, "SET_PARAMETER");
        if (!w->setup || (strcmp(url, w->url) && !(parameters && !strcmp(url, "rtsp://localhost/wfd1.0"))) ||
            Field(rest, "Session", field, sizeof(field)) != 1 || strcmp(field, w->session))
            return 0;
        if (!strcmp(method, "PLAY"))
            w->playing = w->idr = 1;
        else if (!strcmp(method, "PAUSE"))
            w->playing = 0;
        else if (!strcmp(method, "TEARDOWN"))
        {
            w->playing = 0;
            w->done = 1;
        }
        else if (!strcmp(method, "SET_PARAMETER") && !strcmp(body, "wfd_idr_request\r\n"))
            w->idr = 1;
        else if (strcmp(method, "GET_PARAMETER") || *body)
            return 0;
        snprintf(headers, sizeof(headers), "Session: %s\r\n", w->session);
    }
    return Send(w, NULL, NULL, seq, headers, NULL);
}

/* TCP may split headers and bodies or coalesce multiple RTSP messages. */
int WfdInput(WFD *w, const uint8_t *input, size_t length)
{
    if (length >= sizeof(w->input) - w->used || memchr(input, 0, length))
        return 0;
    memcpy(w->input + w->used, input, length);
    w->used += length;
    w->input[w->used] = 0;
    for (;;)
    {
        char value[16], saved, *end = strstr(w->input, "\r\n\r\n");
        const char *p = value;
        unsigned n = 0;
        size_t header, total;
        int found;
        if (!end)
            return w->used < sizeof(w->input) - 1;
        header = end + 4 - w->input;
        *end = 0;
        found = Field(w->input, "Content-Length", value, sizeof(value));
        *end = '\r';
        if (found < 0 || (found && (!Number(&p, 16384, &n) || *p)))
            return 0;
        total = header + n;
        if (total >= sizeof(w->input))
            return 0;
        if (w->used < total)
            return 1;
        *end = 0;
        saved = w->input[total];
        w->input[total] = 0;
        if (!Process(w, w->input, w->input + header))
            return 0;
        w->input[total] = saved;
        w->used -= total;
        memmove(w->input, w->input + total, w->used + 1);
    }
}
