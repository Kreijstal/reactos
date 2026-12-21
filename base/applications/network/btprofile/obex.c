/* SPDX-License-Identifier: GPL-3.0-or-later
 * OBEX client over a reliable stream. One request at a time, no SRM.
 */
#include "profile.h"
#include <string.h>

enum
{
    CONNECT = 0x80, DISCONNECT = 0x81, PUT = 0x02, FINAL = 0x80,
    GET = 0x83, SET_PATH = 0x85, CONTINUE = 0x90, SUCCESS = 0xa0,
    NAME = 0x01, TYPE = 0x42, TARGET = 0x46, BODY = 0x48, END_BODY = 0x49,
    APP_PARAMS = 0x4c, LENGTH = 0xc3, CONNECTION_ID = 0xcb
};

static unsigned Read16(const uint8_t *p)
{
    return ((unsigned)p[0] << 8) | p[1];
}

static void Write16(uint8_t *p, unsigned value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static int Append(OBEX *s, const void *p, size_t length)
{
    if (length > s->mtu - s->length)
        return 0;
    memcpy(s->data + s->length, p, length);
    s->length += length;
    return 1;
}

static int Header(OBEX *s, uint8_t code, const void *data, size_t n)
{
    uint8_t h[3];
    if (n > OBEX_LIMIT)
        return 0;
    h[0] = code;
    Write16(h + 1, (unsigned)n + 3);
    return Append(s, h, sizeof(h)) && Append(s, data, n);
}

static void Begin(OBEX *s, uint8_t opcode)
{
    s->data[0] = opcode;
    s->length = 3;
    if (opcode == SET_PATH)
    {
        s->data[3] = 2; /* Do not create a missing folder. */
        s->data[4] = 0;
        s->length += 2;
    }
    if (s->have_id)
    {
        s->data[s->length++] = CONNECTION_ID;
        Append(s, s->id, 4);
    }
}

static int ObjectHeaders(OBEX *s, const uint16_t *name, const char *type,
                         const uint8_t *params, size_t nparams)
{
    if (name)
    {
        size_t start = s->length;
        if (s->mtu - start < 3)
            return 0;
        s->data[start] = NAME;
        s->length += 3;
        if (*name)
        {
            do
            {
                if (s->mtu - s->length < 2)
                    return 0;
                Write16(s->data + s->length, *name);
                s->length += 2;
            } while (*name++);
        }
        Write16(s->data + start + 1, (unsigned)(s->length - start));
    }
    if (type && !Header(s, TYPE, type, strlen(type) + 1))
        return 0;
    return !nparams || (params && Header(s, APP_PARAMS, params, nparams));
}

static int Exchange(OBEX *s)
{
    BT_STREAM *stream = &s->stream;
    Write16(s->data + 1, (unsigned)s->length);
    s->response = 0;
    if (!stream->write(stream->context, s->data, s->length) ||
        !stream->read(stream->context, s->data, 3))
        return 0;
    s->length = Read16(s->data + 1);
    if (s->length < 3 || s->length > sizeof(s->data) ||
        (s->length > 3 && !stream->read(stream->context, s->data + 3, s->length - 3)))
        return 0;
    s->response = s->data[0];
    return 1;
}

typedef struct
{
    const BT_STREAM *dest;
    uint32_t total, expected;
    int have_length, ended;
} DOWNLOAD;

/* Check every header, including unrecognized extensions. Never use a peer's
 * length to allocate memory or a peer's name to choose a local path. */
static int Parse(OBEX *s, size_t offset, DOWNLOAD *download)
{
    int connecting = offset == 7;
    while (offset < s->length)
    {
        const uint8_t *p = s->data + offset;
        size_t left = s->length - offset, n;
        if ((p[0] >> 6) < 2)
        {
            if (left < 3 || (n = Read16(p + 1)) < 3)
                return 0;
        }
        else
            n = (p[0] >> 6) == 2 ? 2 : 5;
        if (n > left)
            return 0;
        if (p[0] == CONNECTION_ID && connecting)
        {
            if (s->have_id)
                return 0;
            memcpy(s->id, p + 1, 4);
            s->have_id = 1;
        }
        if (download && p[0] == LENGTH)
        {
            uint32_t value = ((uint32_t)Read16(p + 1) << 16) | Read16(p + 3);
            if ((download->have_length && value != download->expected) || value < download->total)
                return 0;
            download->expected = value;
            download->have_length = 1;
        }
        if (p[0] == BODY || p[0] == END_BODY)
        {
            uint32_t count = (uint32_t)n - 3;
            if (!download || download->ended || count > UINT32_MAX - download->total)
                return 0;
            download->total += count;
            if ((download->have_length && download->total > download->expected) ||
                (count && !download->dest->write(download->dest->context, p + 3, count)))
                return 0;
            download->ended = p[0] == END_BODY;
        }
        offset += n;
    }
    return 1;
}

int ObexConnect(OBEX *s, const BT_STREAM *stream, uint16_t service)
{
    static const uint8_t ftp[] = {0xf9,0xec,0x7b,0xc4,0x95,0x3c,0x11,0xd2,0x98,0x4e,0x52,0x54,0x00,0xdc,0x9e,0x09};
    static const uint8_t pbap[] = {0x79,0x61,0x35,0xf0,0xf0,0xc5,0x11,0xd8,0x09,0x66,0x08,0x00,0x20,0x0c,0x9a,0x66};
    static const uint8_t map[] = {0xbb,0x58,0x2b,0x40,0x42,0x0c,0x11,0xdb,0xb0,0xde,0x08,0x00,0x20,0x0c,0x9a,0x66};
    const uint8_t *target = NULL;
    unsigned remote_mtu;

    memset(s, 0, sizeof(*s));
    switch (service)
    {
        case BT_FTP: target = ftp; break;
        case BT_PBAP: target = pbap; break;
        case BT_MAP: target = map; break;
        case BT_OPP: break;
        default: return 0;
    }
    s->stream = *stream;
    s->mtu = sizeof(s->data);
    Begin(s, CONNECT);
    s->data[3] = 0x10;
    s->data[4] = 0;
    Write16(s->data + 5, sizeof(s->data));
    s->length = 7;
    if (target && !Header(s, TARGET, target, 16))
        return 0;
    if (!Exchange(s) || s->response != SUCCESS || s->length < 7 || !Parse(s, 7, NULL))
        return 0;
    remote_mtu = Read16(s->data + 5);
    if (remote_mtu < 255)
        return 0;
    if (remote_mtu < s->mtu)
        s->mtu = remote_mtu;
    return 1;
}

int ObexSetPath(OBEX *s, const uint16_t *name)
{
    Begin(s, SET_PATH);
    return ObjectHeaders(s, name, NULL, NULL, 0) && Exchange(s) &&
           s->response == SUCCESS && Parse(s, 3, NULL);
}

int ObexGet(OBEX *s, const uint16_t *name, const char *type,
            const uint8_t *params, size_t nparams, const BT_STREAM *dest)
{
    DOWNLOAD d = {0};
    unsigned empty = 0;
    d.dest = dest;
    Begin(s, GET);
    if (!ObjectHeaders(s, name, type, params, nparams))
        return 0;
    for (;;)
    {
        uint32_t previous = d.total;
        if (!Exchange(s) || (s->response != SUCCESS && s->response != CONTINUE) || !Parse(s, 3, &d))
            return 0;
        if (s->response == SUCCESS)
            return d.ended && (!d.have_length || d.expected == d.total);
        if (d.ended || (d.total == previous && ++empty > 8))
            return 0;
        if (d.total != previous)
            empty = 0;
        Begin(s, GET);
    }
}

int ObexPut(OBEX *s, const uint16_t *name, const char *type,
            const uint8_t *params, size_t nparams, const BT_STREAM *src, uint32_t size)
{
    uint8_t length[5] = {LENGTH};
    Begin(s, PUT);
    Write16(length + 1, size >> 16);
    Write16(length + 3, size);
    if (!ObjectHeaders(s, name, type, params, nparams) || !Append(s, length, sizeof(length)))
        return 0;
    for (;;)
    {
        size_t space = s->mtu - s->length, count;
        int final = 0;
        if (space >= 3)
        {
            count = space - 3;
            if (count > size)
                count = size;
            final = count == size;
            s->data[s->length++] = final ? END_BODY : BODY;
            Write16(s->data + s->length, (unsigned)count + 3);
            s->length += 2;
            if (count && !src->read(src->context, s->data + s->length, count))
                return 0;
            s->length += count;
            size -= (uint32_t)count;
        }
        if (final)
            s->data[0] |= FINAL;
        if (!Exchange(s) || s->response != (final ? SUCCESS : CONTINUE) || !Parse(s, 3, NULL))
            return 0;
        if (final)
            return 1;
        Begin(s, PUT);
    }
}

int ObexDisconnect(OBEX *s)
{
    Begin(s, DISCONNECT);
    return Exchange(s) && s->response == SUCCESS && Parse(s, 3, NULL);
}
