/* SPDX-License-Identifier: GPL-3.0-or-later
 * Receiver for the WFD baseline stream. Fixed PIDs from WFD Annex D.
 */
#include "demux.h"
#include <stdlib.h>
#include <string.h>
#include <h264bsd_decoder.h>

#define MAX_PICTURE (1024 * 1024)
struct CAST_DECODER
{
    storage_t avc;
    CAST_DISPLAY display;
    CAST_PLAY play;
    void *context;
    uint32_t pixels[WFD_WIDTH * WFD_HEIGHT];
    uint8_t video[MAX_PICTURE + 32], audio[1920];
    size_t picture, pcm;
    uint32_t ssrc, frame;
    uint16_t sequence;
    int seen, inVideo, inAudio, waitKey;
};

CAST_DECODER *CastDecoder(CAST_DISPLAY display, CAST_PLAY play, void *context)
{
    CAST_DECODER *d = calloc(1, sizeof(*d));
    if (!d || !display || h264bsdInit(&d->avc, 1))
    {
        free(d);
        return NULL;
    }
    d->context = context;
    d->display = display;
    d->play = play;
    d->waitKey = 1;
    return d;
}

void CastFreeDecoder(CAST_DECODER *d)
{
    if (d)
    {
        h264bsdShutdown(&d->avc);
        free(d);
    }
}

static int HasIDR(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 3; i < n; ++i)
        if (!p[i-3] && !p[i-2] && p[i-1] == 1 && (p[i] & 31) == 5)
            return 1;
    return 0;
}

int CastFlush(CAST_DECODER *d)
{
    uint8_t *data = d->video;
    unsigned n = (unsigned)d->picture, stalled = 0;
    d->inVideo = 0;
    d->picture = 0;
    if (!n || (d->waitKey && !HasIDR(data, n)))
        return 1;
    d->waitKey = 0;
    memset(data + n, 0, 32);
    while (n)
    {
        u32 used = 0, id, key, errors;
        u32 result = h264bsdDecode(&d->avc, data, n, d->frame, &used);
        if (used > n || (!used && ++stalled > 2))
            return 0;
        if (used)
            stalled = 0;
        data += used;
        n -= used;
        if (result == H264BSD_HDRS_RDY || result == H264BSD_PIC_RDY)
        {
            if (h264bsdPicWidth(&d->avc) != WFD_WIDTH / 16 ||
                h264bsdPicHeight(&d->avc) != WFD_HEIGHT / 16)
                return 0;
            if (result == H264BSD_PIC_RDY)
            {
                uint8_t *p = h264bsdNextOutputPicture(&d->avc, &id, &key, &errors);
                if (!p)
                    return 0;
                h264bsdConvertToBGRA(WFD_WIDTH, WFD_HEIGHT, p, d->pixels);
                if (!d->display(d->context, d->pixels))
                    return 0;
                ++d->frame;
            }
        }
        else if (result != H264BSD_RDY)
            return 0;
    }
    return 1;
}

static int TransportPacket(CAST_DECODER *d, const uint8_t *packet)
{
    size_t offset = 4;
    unsigned pid = ((packet[1] & 31) << 8) | packet[2];
    int audio = pid == 0x1100;
    if (packet[0] != 0x47 || (packet[1] & 0x80) || (packet[3] & 0xc0) || !(packet[3] & 0x30))
        return 0;
    if (!(packet[3] & 0x10) || (pid != 0x1011 && !audio))
        return 1;
    if (audio && !d->play)
        return 0;
    if (packet[3] & 0x20)
        offset += packet[4] + 1;
    if (offset >= 188)
        return 0;
    if (packet[1] & 0x40)
    {
        const uint8_t *pes = packet + offset;
        if (offset + 9 > 188 || pes[0] || pes[1] || pes[2] != 1 ||
            pes[3] != (audio ? 0xbd : 0xe0) || (pes[6] & 0xf0) != 0x80 ||
            (pes[7] & 1) || pes[8] > 188 - offset - 9)
            return 0;
        offset += 9 + pes[8];
        if (audio)
        {
            if (offset + 4 > 188 || memcmp(packet + offset, "\xa0\x06\x00\x11", 4))
                return 0;
            d->pcm = 0;
            d->inAudio = 1;
            offset += 4;
        }
        else
        {
            if (!CastFlush(d))
                return 0;
            d->inVideo = 1;
        }
    }
    if (audio && d->inAudio)
    {
        if (188 - offset > sizeof(d->audio) - d->pcm)
            return 0;
        memcpy(d->audio + d->pcm, packet + offset, 188 - offset);
        d->pcm += 188 - offset;
        if (d->pcm == sizeof(d->audio))
        {
            int16_t samples[960];
            size_t i;
            for (i = 0; i < 960; ++i)
                samples[i] = (int16_t)(d->audio[2*i] * 256 + d->audio[2*i+1]);
            d->inAudio = 0;
            return d->play(d->context, samples);
        }
    }
    if (!audio && d->inVideo)
    {
        if (188 - offset > MAX_PICTURE - d->picture)
            return 0;
        memcpy(d->video + d->picture, packet + offset, 188 - offset);
        d->picture += 188 - offset;
    }
    return 1;
}

int CastReceive(CAST_DECODER *d, const uint8_t *p, size_t n)
{
    uint16_t seq;
    uint32_t id;
    if (n <= 12 || n > 1328 || (n - 12) % 188 || p[0] != 0x80 || (p[1] & 127) != 33)
        return 0;
    seq = (uint16_t)(p[2] * 256 + p[3]);
    memcpy(&id, p + 8, 4);
    if (d->seen && d->ssrc != id)
        return 0;
    if (d->seen && seq != d->sequence)
    {
        if ((int16_t)(seq - d->sequence) < 0)
            return 1;
        d->inAudio = d->inVideo = 0;
        d->pcm = d->picture = 0;
        d->waitKey = 1;
    }
    d->ssrc = id;
    d->seen = 1;
    d->sequence = (uint16_t)(seq + 1);
    for (p += 12, n -= 12; n; n -= 188, p += 188)
        if (!TransportPacket(d, p))
            return 0;
    return 1;
}
