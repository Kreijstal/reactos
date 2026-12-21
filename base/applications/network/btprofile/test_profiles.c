/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host tests. The scripted peer and local file use the same stream API as
 * the real RFCOMM client, without requiring a controller or a system DLL.
 */
#include "profile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <uchar.h>

typedef struct
{
    const uint8_t *input;
    size_t available;
    uint8_t output[8192];
    size_t used, writes;
    size_t offsets[64];
} SCRIPT;

static int Read(void *context, uint8_t *bytes, size_t n)
{
    SCRIPT *s = context;
    if (s->available < n)
        return 0;
    memcpy(bytes, s->input, n);
    s->input += n;
    s->available -= n;
    return 1;
}

static int Write(void *context, const uint8_t *bytes, size_t n)
{
    SCRIPT *s = context;
    assert(s->used + n <= sizeof(s->output) && s->writes < 64);
    s->offsets[s->writes++] = s->used;
    memcpy(s->output + s->used, bytes, n);
    s->used += n;
    return 1;
}

static BT_STREAM Init(SCRIPT *s, const void *input, size_t n)
{
    BT_STREAM stream = {s, Read, Write};
    memset(s, 0, sizeof(*s));
    s->input = input;
    s->available = n;
    return stream;
}

#define ACCEPT 0xa0,0,12,0x10,0,0,255,0xcb,1,2,3,4
#define OK 0xa0,0,3
#define MORE 0x90,0,3

static void TestGet(void)
{
    const uint8_t response[] = {ACCEPT, OK,
        0x90,0,13,0xc3,0,0,0,5,0x48,0,5,'h','e',
        0xa0,0,9,0x49,0,6,'l','l','o', OK};
    SCRIPT wire, dest;
    BT_STREAM stream = Init(&wire, response, sizeof(response)), file = Init(&dest, NULL, 0);
    OBEX session;
    const uint8_t *p;
    assert(ObexConnect(&session, &stream, BT_FTP));
    assert(wire.used == 26 && wire.output[7] == 0x46 && wire.output[10] == 0xf9);
    assert(ObexSetPath(&session, u"照片"));
    p = wire.output + wire.offsets[1];
    assert(p[0] == 0x85 && p[3] == 2 && p[5] == 0xcb && p[10] == 1 &&
           !memcmp(p + 13, "\x71\x67\x72\x47\0\0", 6));
    assert(ObexGet(&session, u"hello", NULL, NULL, 0, &file));
    assert(dest.used == 5 && !memcmp(dest.output, "hello", 5));
    assert(!memcmp(wire.output + wire.offsets[3], "\x83\0\x08\xcb\1\2\3\4", 8));
    assert(ObexDisconnect(&session) && !wire.available);
}

static void TestPut(void)
{
    const uint8_t response[] = {ACCEPT, MORE, MORE, OK, OK};
    uint8_t data[600];
    SCRIPT wire, src;
    BT_STREAM stream = Init(&wire, response, sizeof(response)), file = Init(&src, data, sizeof(data));
    OBEX session;
    unsigned i;
    size_t copied = 0;
    for (i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)i;
    assert(ObexConnect(&session, &stream, BT_OPP));
    assert(wire.used == 7);
    assert(ObexPut(&session, u"x", NULL, NULL, 0, &file, sizeof(data)));
    assert(src.available == 0 && wire.writes == 4);
    for (i = 1; i <= 3; ++i)
    {
        const uint8_t *p = wire.output + wire.offsets[i];
        unsigned h = (i == 1 ? 20 : 8);
        unsigned size = p[h + 1] * 256u + p[h + 2];
        assert(p[0] == (i == 3 ? 0x82 : 2) && p[1] == 0 && p[2] == h + size);
        assert(p[h] == (i == 3 ? 0x49 : 0x48) && size >= 3);
        assert(copied + size - 3 <= sizeof(data) && !memcmp(p + h + 3, data + copied, size - 3));
        copied += size - 3;
    }
    assert(copied == sizeof(data));
    assert(ObexPut(&session, u"empty", NULL, NULL, 0, &file, 0));
    assert(wire.output[wire.used - 3] == 0x49 && wire.output[wire.used - 1] == 3);
}

static void TestPhone(void)
{
    const uint8_t response[] = {ACCEPT,0xa0,0,6,0x49,0,3,OK};
    const uint8_t utf8[] = {0x14,1,1};
    SCRIPT wire, dest;
    BT_STREAM stream = Init(&wire, response, sizeof(response)), file = Init(&dest, NULL, 0);
    OBEX session;
    assert(ObexConnect(&session, &stream, BT_PBAP) && wire.output[10] == 0x79);
    assert(ObexGet(&session, u"telecom/pb.vcf", "x-bt/phonebook", NULL, 0, &file));
    assert(ObexDisconnect(&session));
    stream = Init(&wire, response, sizeof(response));
    assert(ObexConnect(&session, &stream, BT_MAP) && wire.output[10] == 0xbb);
    assert(ObexGet(&session, u"01", "x-bt/message", utf8, sizeof(utf8), &file));
    assert(!memcmp(wire.output + wire.used - 6, "\x4c\0\x06\x14\1\1", 6));
}

static void TestBadPeer(void)
{
    static const uint8_t invalid[][32] = {
        {ACCEPT, 0xa0,0,2},
        {ACCEPT, 0xa0,0x10,1},
        {ACCEPT, 0xa0,0,6,0x49,0,2},
        {ACCEPT, 0xa0,0,6,0x49,0,4},
        {ACCEPT, 0xa0,0,4,0xcb},
        {ACCEPT, 0xa0,0,11,0xc3,0,0,0,1,0x49,0,3},
        {ACCEPT, 0xa0,0,9,0x49,0,3,0x49,0,3},
        {ACCEPT, 0x90,0,6,0x49,0,3},
        {ACCEPT, 0xc3,0,3},
        {ACCEPT, 0xa0,0,3}
    };
    static const uint8_t too_small[] = {0xa0,0,7,0x10,0,0,254};
    SCRIPT wire, dest;
    BT_STREAM stream = Init(&wire, too_small, sizeof(too_small)), file = Init(&dest, NULL, 0);
    OBEX session;
    unsigned i;
    assert(!ObexConnect(&session, &stream, BT_OPP));
    for (i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i)
    {
        stream = Init(&wire, invalid[i], sizeof(invalid[i]));
        assert(ObexConnect(&session, &stream, BT_FTP));
        assert(!ObexGet(&session, u"n", NULL, NULL, 0, &file));
    }
}

static void TestControl(void)
{
    uint8_t status;
    const uint8_t sim[] = {1,1,0,0, 1,0,0,1, 0,0,0,0,
                           0x11,1,0,0, 8,0,0,1, 1,0,0,0,
                           0x10,2,0,0, 2,0,0,1, 0,0,0,0, 7,0,0,1, 0x90,0,0,0,
                           3,0,0,0};
    const uint8_t malformed[] = {1,1,0,0, 1,0,255,255};
    const char replies[] = "\r\n+BRSF: 1\r\nOK\r\n+CIND: (\"call\",(0,1))\r\nOK\r\n"
                           "+CIND: 0\r\nOK\r\nOK\r\nRING\r\nOK\r\n";
    SCRIPT wire;
    BT_STREAM stream = Init(&wire, replies, strlen(replies));
    assert(BtCall(&stream, BT_HFP_AG, BT_ANSWER, NULL));
    assert(!strcmp((char *)wire.output, "AT+BRSF=0\rAT+CIND=?\rAT+CIND?\rAT+CMER=3,0,0,1\rATA\r"));
    stream = Init(&wire, "ERROR\r", 6);
    assert(!BtCall(&stream, BT_HFP_AG, BT_HANGUP, NULL) && wire.writes == 1);
    stream = Init(&wire, "OK\r", 3);
    assert(BtCall(&stream, BT_HSP_AG, BT_BUTTON, NULL));
    assert(!strcmp((char *)wire.output, "AT+CKPD=200\r"));
    stream = Init(&wire, sim, sizeof(sim));
    assert(BtSapStatus(&stream, &status) && status == 0x90 && wire.writes == 3);
    stream = Init(&wire, malformed, sizeof(malformed));
    assert(!BtSapStatus(&stream, &status));
}

static void TestLe(void)
{
    const uint8_t add[] = {2,1,6,5,4,3,2,1,0xf,0xcc,0xbb,0xaa,2,0xff,0xff,1,0xff,0xff,0xff,0xff,0};
    uint8_t out[21], data[39] = {0};
    uint64_t address;
    SCRIPT wire;
    BT_STREAM bearer = Init(&wire, NULL, 0);
    BT_MESH_RX rx = {0};
    assert(!BtAddress(u"01:02:03:04:05", &address));
    assert(!BtAddress(u"01-02:03:04:05:06", &address));
    assert(!BtAddress(u"0102030405067", &address));
    assert(BtAddress(u"01:02:03:04:05:06", &address) && address == 0x010203040506ULL);
    assert(BtBassAdd(out, address, 1, 15, 0xaabbcc) && !memcmp(out, add, sizeof(add)));
    assert(!BtBassAdd(out, address, 2, 15, 0));
    assert(!BtBassAdd(out, address, 1, 16, 0));
    assert(!BtBassAdd(out, address, 1, 0, 0x1000000));
    for (size_t i = 0; i < sizeof(data); ++i)
        data[i] = (uint8_t)i;
    assert(BtMeshSend(&bearer, 0, data, sizeof(data)));
    assert(wire.writes == 3 && wire.used == 42);
    assert(wire.output[0] == 0x40 && wire.output[20] == 0x80 && wire.output[40] == 0xc0);
    assert(BtMeshSend(&bearer, 2, data, 19) && wire.output[42] == 2);
    assert(!BtMeshSend(&bearer, 3, data, 19));
    assert(BtMeshReceive(&rx, wire.output + 20, 20) < 0);
    assert(BtMeshReceive(&rx, wire.output, 20) == 0);
    assert(BtMeshReceive(&rx, wire.output, 20) < 0);
    assert(BtMeshReceive(&rx, (uint8_t[]){0xc1, 0}, 2) < 0);
    assert(BtMeshReceive(&rx, wire.output + 20, 20) == 0);
    assert(BtMeshReceive(&rx, wire.output + 40, 2) == 1);
    assert(rx.type == 0 && rx.length == sizeof(data) && !memcmp(data, rx.data, sizeof(data)));
    assert(BtMeshReceive(&rx, wire.output + 20, 31) < 0);
    rx.length = 0;
    assert(BtMeshReceive(&rx, wire.output + 42, 20) == 1 && rx.type == 2 && rx.length == 19);
}

int main(void)
{
    TestGet();
    TestPut();
    TestPhone();
    TestBadPeer();
    TestControl();
    TestLe();
    puts("PASS: OBEX, FTP, OPP, PBAP, MAP, HFP/HSP control, SAP status, BASS, Mesh Proxy SAR");
    return 0;
}
