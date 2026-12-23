/* SPDX-License-Identifier: GPL-3.0-or-later
 * Wi-Fi Display Annex D. One video access unit per PES. Pack up to
 * seven TS packets into each RTP datagram to fit the IPv4 path MTU.
 */
#include "cast.h"
#include <string.h>

typedef struct
{
    CAST_MUX *mux;
    uint8_t bytes[12 + 7 * 188];
    size_t used;
} DATAGRAM;

static void Write32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static int Flush(DATAGRAM *d)
{
    uint16_t seq = d->mux->sequence++;
    d->bytes[2] = seq >> 8;
    d->bytes[3] = seq;
    if (!d->mux->send(d->mux->context, d->bytes, d->used))
        return 0;
    d->used = 12;
    return 1;
}

static uint8_t *Packet(DATAGRAM *d, unsigned pid, int first, uint8_t control)
{
    uint8_t *p;
    if (d->used == sizeof(d->bytes) && !Flush(d))
        return NULL;
    p = d->bytes + d->used;
    d->used += 188;
    memset(p, 0xff, 188);
    p[0] = 0x47;
    p[1] = (pid >> 8) | (first ? 0x40 : 0);
    p[2] = pid;
    p[3] = control;
    return p + 4;
}

static void Section(uint8_t *p, const uint8_t *data, size_t length)
{
    uint32_t crc = 0xffffffff;
    size_t i;
    unsigned bit;
    *p++ = 0; /* pointer_field */
    for (i = 0; i < length; ++i)
    {
        *p++ = data[i];
        crc ^= (uint32_t)data[i] << 24;
        for (bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7u : 0);
    }
    Write32(p, crc);
}

static int Multiplex(CAST_MUX *mux, const uint8_t *data, size_t length, uint32_t clock, int audio)
{
    static const uint8_t pat[] = {0,0xb0,13,0,1,0xc1,0,0,0,1,0xe1,0};
    static const uint8_t pmt[] = {
        2,0xb0,22,0,1,0xc1,0,0,0xf0,0,0xf0,0,
        0x1b,0xf0,0x11,0xf0,4,0x2a,2,0x7e,0x1f /* AVC timing and HRD descriptor */
    };
    static const uint8_t stereo[] = {
        2,0xb0,31,0,1,0xc1,0,0,0xf0,0,0xf0,0,
        0x1b,0xf0,0x11,0xf0,4,0x2a,2,0x7e,0x1f,
        0x83,0xf1,0,0xf0,4,0x83,2,0x46,0x2f /* 48 kHz, stereo LPCM */
    };
    uint8_t pes[] = {0,0,1,0xe0,0,0,0x84,0x80,5,0,0,0,0,0,0,0,0,1,9,0xf0};
    DATAGRAM d;
    uint8_t *p;
    uint64_t pts = (uint64_t)clock + 9000;
    unsigned header = sizeof(pes);
    uint8_t *counter = audio ? &mux->audioCounter : &mux->video;

    if (!length || !data)
        return 0;
    d.used = 12;
    d.mux = mux;
    d.bytes[0] = 0x80;
    d.bytes[1] = 33; /* MP2T */
    Write32(d.bytes + 4, clock);
    Write32(d.bytes + 8, mux->ssrc);
    if (audio)
    {
        /* Six 80-sample access units and a four-byte private header. */
        pes[3] = 0xbd;
        pes[4] = (uint8_t)((length + header - 6) >> 8);
        pes[5] = (uint8_t)(length + header - 6);
        pes[8] = 7;
        pes[14] = pes[15] = 0xff;
        pes[16] = 0xa0;
        pes[17] = 6;
        pes[18] = 0;
        pes[19] = 0x11;
    }
    else
    {
        Section(Packet(&d, 0, 1, 0x10 | (mux->pat++ & 15)), pat, sizeof(pat));
        Section(Packet(&d, 0x100, 1, 0x10 | (mux->pmt++ & 15)),
                mux->audio ? stereo : pmt, mux->audio ? sizeof(stereo) : sizeof(pmt));
        p = Packet(&d, 0x1000, 0, 0x20);
        p[0] = 183;
        p[1] = 0x10;
        Write32(p + 2, clock >> 1);
        p[6] = (clock << 7) | 0x7e;
        p[7] = 0;
    }
    pes[9] = 0x21 | ((pts >> 29) & 14);
    pes[10] = pts >> 22;
    pes[11] = (pts >> 14) | 1;
    pes[12] = pts >> 7;
    pes[13] = (pts << 1) | 1;
    while (length)
    {
        size_t n = length < 184 - header ? length : 184 - header;
        unsigned pad = 184 - header - (unsigned)n;
        p = Packet(&d, audio ? 0x1100 : 0x1011, header != 0, (pad ? 0x30 : 0x10) | ((*counter)++ & 15));
        if (!p)
            return 0;
        if (pad)
        {
            p[0] = pad - 1;
            if (pad > 1)
                p[1] = 0;
            p += pad;
        }
        if (header)
        {
            memcpy(p, pes, header);
            p += header;
            header = 0;
        }
        memcpy(p, data, n);
        data += n;
        length -= n;
    }
    return Flush(&d);
}

int CastMux(CAST_MUX *mux, const uint8_t *data, size_t length, uint32_t clock)
{
    return Multiplex(mux, data, length, clock, 0);
}

int CastMuxAudio(CAST_MUX *mux, const int16_t *samples, uint32_t clock)
{
    uint8_t bytes[1920];
    unsigned i;
    if (!mux->audio || !samples)
        return 0;
    for (i = 0; i < 960; ++i)
    {
        bytes[i * 2] = (uint16_t)samples[i] >> 8;
        bytes[i * 2 + 1] = (uint8_t)samples[i];
    }
    return Multiplex(mux, bytes, sizeof(bytes), clock, 1);
}
