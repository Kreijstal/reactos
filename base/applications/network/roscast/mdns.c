/* SPDX-License-Identifier: GPL-3.0-or-later
 * MS-MICE 3.1.3, DNS-SD over IPv4 multicast DNS.
 */
#include "mdns.h"
#include <string.h>
#ifdef _WIN32
#define strcasecmp _stricmp
#else
#include <strings.h>
#endif

static const char service[] = "_display._tcp.local";
static const uint8_t labels[] = {8,'_','d','i','s','p','l','a','y',4,'_','t','c','p',5,'l','o','c','a','l',0};

static unsigned Read16(const uint8_t *p)
{
    return p[0] * 256 + p[1];
}

static void Write16(uint8_t *p, unsigned value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

static int Name(const uint8_t *data, size_t size, size_t *offset, char *out)
{
    size_t i = *offset, chars = 0, after = 0;
    unsigned hops = 0;
    while (i < size)
    {
        unsigned n = data[i++];
        if (!n)
        {
            out[chars] = 0;
            *offset = after ? after : i;
            return 1;
        }
        if ((n & 192) == 192)
        {
            unsigned next;
            if (i == size || ++hops > 16)
                return 0;
            next = (n & 63) * 256 + data[i++];
            if (next >= i - 2)
                return 0;
            if (!after)
                after = i;
            i = next;
            continue;
        }
        if (n > 63 || i + n > size || chars + 1 + n >= 256)
            return 0;
        if (chars)
            out[chars++] = '.';
        while (n--)
        {
            if (data[i] < 32 || data[i] == 127)
                return 0;
            out[chars++] = (char)data[i++];
        }
    }
    return 0;
}

size_t DisplayQuery(uint8_t *p)
{
    memset(p, 0, 12);
    p[5] = 1;
    memcpy(p + 12, labels, sizeof(labels));
    Write16(p + 12 + sizeof(labels), 12);
    Write16(p + 14 + sizeof(labels), 1);
    return 16 + sizeof(labels);
}

int DisplayQuestion(const uint8_t *p, size_t n)
{
    char field[256];
    size_t at = 12;
    unsigned count;
    if (n < 12 || (p[2] & 0xf8))
        return 0;
    for (count = Read16(p + 4); count; --count)
    {
        if (!Name(p, n, &at, field) || n - at < 4)
            return 0;
        if (!strcasecmp(field, service) && (Read16(p+at) == 12 || Read16(p+at) == 255) &&
            (Read16(p+at+2) & 32767) == 1)
            return 1;
        at += 4;
    }
    return 0;
}

static uint8_t *Record(uint8_t *p, unsigned type, unsigned n)
{
    Write16(p, type);
    Write16(p+2, 1);
    Write16(p+4, 0);
    Write16(p+6, 10);
    Write16(p+8, n);
    return p + 10;
}

size_t DisplayAnswer(uint8_t *p, const char *name, const char *id, const uint8_t *ip, unsigned transaction)
{
    size_t len = strlen(name), idlen = strlen(id);
    uint8_t *q;
    unsigned instance, host;
    if (!len || len > 63 || idlen > 40 || strchr(name, '.'))
        return 0;
    q = p + DisplayQuery(p);
    Write16(p, transaction);
    p[2] = 0x84;
    p[7] = 1;
    p[11] = 3;
    Write16(q, 0xc00c);
    q = Record(q+2, 12, len + 3);
    instance = (unsigned)(q - p);
    *q++ = (uint8_t)len;
    memcpy(q, name, len);
    q += len;
    Write16(q, 0xc00c);
    q += 2;
    Write16(q, 0xc000 | instance);
    q = Record(q+2, 33, len + 14);
    memset(q, 0, 4);
    Write16(q+4, 7250);
    q += 6;
    host = (unsigned)(q - p);
    *q++ = (uint8_t)len;
    memcpy(q, name, len);
    q += len;
    memcpy(q, "\005local", 7);
    q += 7;
    Write16(q, 0xc000 | instance);
    q = Record(q+2, 16, idlen + 14);
    *q++ = (uint8_t)(idlen + 13);
    memcpy(q, "container_id=", 13);
    memcpy(q + 13, id, idlen);
    q += 13 + idlen;
    Write16(q, 0xc000 | host);
    q = Record(q+2, 1, 4);
    memcpy(q, ip, 4);
    return q + 4 - p;
}

int DisplayName(const uint8_t *p, size_t n, char *name)
{
    char field[256], instance[256] = "", srv[256] = "";
    size_t i = 12, len;
    unsigned count;
    if (n < 12 || (p[2] & 0xf8) != 0x80 || (p[3] & 15))
        return 0;
    for (count = Read16(p+4); count; --count)
    {
        if (!Name(p, n, &i, field) || n - i < 4)
            return 0;
        i += 4;
    }
    count = Read16(p+6) + Read16(p+8) + Read16(p+10);
    while (count--)
    {
        unsigned type, size;
        size_t data;
        if (!Name(p, n, &i, field) || n - i < 10)
            return 0;
        type = Read16(p+i);
        size = Read16(p+i+8);
        data = i + 10;
        if (size > n - data)
            return 0;
        if ((Read16(p+i+2) & 32767) == 1 && (Read16(p+i+4) || Read16(p+i+6)))
        {
            size_t pos = data;
            if (type == 12 && !strcasecmp(field, service) &&
                (!Name(p, n, &pos, instance) || pos != data + size))
                return 0;
            if (type == 33 && size >= 7 && Read16(p+data+4) == 7250)
                strcpy(srv, field);
        }
        i = data + size;
    }
    len = strlen(instance);
    if (len <= sizeof(service) || strcasecmp(srv, instance))
        return 0;
    len -= sizeof(service);
    if (len > 63 || instance[len] != '.' || strcasecmp(instance + len + 1, service))
        return 0;
    memcpy(name, instance, len);
    name[len] = 0;
    return 1;
}
