/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "profile.h"
#include <string.h>

int BtAddress(const uint16_t *text, uint64_t *address)
{
    uint64_t result = 0;
    unsigned i, separator = 0;
    for (i = 0; i < 12; ++i)
    {
        unsigned digit;
        if (i == 2 && (*text == ':' || *text == '-'))
            separator = *text;
        if (separator && !(i & 1) && *text++ != separator)
            return 0;
        digit = *text++;
        if (digit >= '0' && digit <= '9')
            digit -= '0';
        else if ((digit | 32) >= 'a' && (digit | 32) <= 'f')
            digit = (digit | 32) - 'a' + 10;
        else
            return 0;
        result = (result << 4) | digit;
    }
    if (*text || !result)
        return 0;
    *address = result;
    return 1;
}

static int At(const BT_STREAM *s, const char *request, const char *prefix,
              void (*report)(const char *))
{
    unsigned i, used = 0;
    int seen = !prefix;
    char line[512];
    if (!s->write(s->context, (const uint8_t *)request, strlen(request)))
        return 0;
    for (i = 0; i < 4096; ++i)
    {
        uint8_t byte;
        if (!s->read(s->context, &byte, 1))
            return 0;
        if (byte == '\r' || byte == '\n')
        {
            if (!used)
                continue;
            line[used] = 0;
            used = 0;
            if (!strcmp(line, "OK"))
                return seen;
            if (report)
                report(line);
            if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR", 10))
                return 0;
            if (prefix && !strncmp(line, prefix, strlen(prefix)))
                seen = 1;
        }
        else
        {
            if (used == sizeof(line) - 1 || byte < 32 || byte > 126)
                return 0;
            line[used++] = (char)byte;
        }
    }
    return 0;
}

int BtCall(const BT_STREAM *s, uint16_t service, enum BT_CALL command,
           void (*report)(const char *))
{
    if (service == BT_HSP_AG)
        return command == BT_BUTTON && At(s, "AT+CKPD=200\r", NULL, report);
    if (service != BT_HFP_AG || command == BT_BUTTON)
        return 0;

    /* Minimum hands-free service-level connection. No codec negotiation,
     * three-way calling or HF indicators advertised. */
    if (!At(s, "AT+BRSF=0\r", "+BRSF:", report) ||
        !At(s, "AT+CIND=?\r", "+CIND:", report) ||
        !At(s, "AT+CIND?\r", "+CIND:", report) ||
        !At(s, "AT+CMER=3,0,0,1\r", NULL, report))
        return 0;
    switch (command)
    {
        case BT_STATUS: return 1;
        case BT_ANSWER: return At(s, "ATA\r", NULL, report);
        case BT_HANGUP: return At(s, "AT+CHUP\r", NULL, report);
        default: return 0;
    }
}

/* SAP messages have no total length field. Each parameter is padded to
 * four bytes. Account for the complete message against the negotiated
 * 512-byte limit, including parameters the caller does not need. */
static int SapReply(const BT_STREAM *s, uint8_t wanted, uint8_t *reader)
{
    unsigned attempt;
    for (attempt = 0; attempt < 8; ++attempt)
    {
        uint8_t header[4], param[4], value[512];
        unsigned i, remaining = sizeof(value) - sizeof(header);
        int result = -1, status = -1;
        if (!s->read(s->context, header, sizeof(header)))
            return 0;
        for (i = 0; i < header[1]; ++i)
        {
            unsigned n, padded;
            if (remaining < 4 || !s->read(s->context, param, 4))
                return 0;
            n = (param[2] << 8) | param[3];
            padded = (n + 3u) & ~3u;
            if (padded > remaining - 4 || (padded && !s->read(s->context, value, padded)))
                return 0;
            remaining -= 4 + padded;
            if (n != 1)
                continue;
            if ((wanted == 1 && param[0] == 1) || (wanted == 0x10 && param[0] == 2))
                result = value[0];
            if (param[0] == 7)
                status = value[0];
        }
        if (header[0] == 0x11) /* Asynchronous card status indication */
            continue;
        if (header[0] != wanted)
            return 0;
        if (wanted == 3)
            return header[1] == 0;
        if (result != 0 || (reader && status < 0))
            return 0;
        if (reader)
            *reader = (uint8_t)status;
        return 1;
    }
    return 0;
}

int BtSapStatus(const BT_STREAM *s, uint8_t *status)
{
    static const uint8_t connect[] = {0,1,0,0, 0,0,0,2, 2,0,0,0};
    static const uint8_t query[] = {0x0f,0,0,0};
    static const uint8_t disconnect[] = {2,0,0,0};
    int ok;
    if (!s->write(s->context, connect, sizeof(connect)) || !SapReply(s, 1, NULL))
        return 0;
    ok = s->write(s->context, query, sizeof(query)) && SapReply(s, 0x10, status);
    return s->write(s->context, disconnect, sizeof(disconnect)) && SapReply(s, 3, NULL) && ok;
}

/* BASS Add Source, one subgroup, receiver selects its BIS and obtains
 * periodic advertising itself (no PAST). All multibyte fields are LE. */
int BtBassAdd(uint8_t out[21], uint64_t address, unsigned type, unsigned sid, uint32_t broadcast)
{
    unsigned i;
    if (!address || (address >> 48) || type > 1 || sid > 15 || broadcast > 0xffffff)
        return 0;
    out[0] = 2;
    out[1] = (uint8_t)type;
    for (i = 0; i < 6; ++i)
        out[2 + i] = (uint8_t)(address >> (8 * i));
    out[8] = (uint8_t)sid;
    for (i = 0; i < 3; ++i)
        out[9 + i] = (uint8_t)(broadcast >> (8 * i));
    out[12] = 2;
    out[13] = out[14] = 0xff; /* Unknown PA interval */
    out[15] = 1;
    memset(out + 16, 0xff, 4);
    out[20] = 0;
    return 1;
}

/* ATT_MTU 23 always fits a 20-byte value. Fragment a caller-supplied,
 * already protected Network PDU, beacon, or proxy configuration PDU. */
int BtMeshSend(const BT_STREAM *bearer, unsigned type, const uint8_t *pdu, size_t length)
{
    uint8_t value[20];
    size_t offset = 0;
    if (type > 2 || !length || length > 65)
        return 0;
    while (offset != length)
    {
        size_t n = length - offset;
        unsigned sar = offset ? 3 : 0;
        if (n > sizeof(value) - 1)
        {
            sar = offset ? 2 : 1;
            n = sizeof(value) - 1;
        }
        value[0] = (uint8_t)((sar << 6) | type);
        memcpy(value + 1, pdu + offset, n);
        if (!bearer->write(bearer->context, value, n + 1))
            return 0;
        offset += n;
    }
    return 1;
}

/* Return 0 for an intermediate segment, 1 for a complete message, -1
 * for a broken sequence. A receiver must discard its state on failure. */
int BtMeshReceive(BT_MESH_RX *message, const uint8_t *value, size_t length)
{
    unsigned sar, type;
    if (length < 2 || length - 1 > sizeof(message->data) - message->length)
        return -1;
    sar = value[0] >> 6;
    type = value[0] & 63;
    if (type > 2 || (message->length ? (sar < 2 || message->type != type) : sar > 1))
        return -1;
    message->type = type;
    memcpy(message->data + message->length, value + 1, length - 1);
    message->length += length - 1;
    return sar == 0 || sar == 3;
}
