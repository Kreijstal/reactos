/* SPDX-License-Identifier: GPL-3.0-or-later */
#include <assert.h>
#include <stdio.h>
#include <ntdef.h>
#include "../libernt/include/libernt/drivers/bthlocal.h"
#include "../btha2dp/sbc.h"
#include "../hidavrcp/metadata.h"
#include "../bthpan/bnep.h"

static void TestPan(void)
{
    UCHAR local[6] = {0, 1, 2, 3, 4, 5}, peer[6] = {6, 7, 8, 9, 10, 11};
    UCHAR frame[BNEP_FRAME] = {0}, out[BNEP_FRAME], packet[BNEP_MTU] = {0};
    UCHAR compressed[] = {2, 8, 0, 'a', 'b'};
    UCHAR extension[] = {0x82, 8, 0, 1, 1, 7, 'a', 'b'};
    UCHAR response[] = {1, 2, 0, 0};
    ULONG n, i;

    assert(sizeof(BnepSetup) == 7 && BnepSetup[4] == 0x16 && BnepSetup[6] == 0x15);
    assert(BnepDecode(response, sizeof(response), local, peer, out, &n) == PanReady);
    response[3] = 4;
    assert(BnepDecode(response, sizeof(response), local, peer, out, &n) == PanRefused);
    response[1] = 5;
    assert(BnepDecode(response, sizeof(response), local, peer, out, &n) == PanReply);
    assert(n == 4 && out[1] == 6 && out[3] == 1);
    memcpy(frame, local, 6);
    memcpy(frame + 6, peer, 6);
    memcpy(frame + 12, compressed + 1, 4);
    assert(BnepEncode(packet, frame, sizeof(frame)) == BNEP_FRAME + 1);
    assert(BnepDecode(packet, BNEP_FRAME + 1, local, peer, out, &n) == PanEthernet);
    assert(n == sizeof(frame) && !memcmp(frame, out, n));
    assert(BnepDecode(packet, BNEP_FRAME + 2, local, peer, out, &n) == PanDrop);
    assert(BnepDecode(compressed, sizeof(compressed), local, peer, out, &n) == PanEthernet);
    assert(n == 16 && !memcmp(frame, out, n));
    for (i = 3; i <= 4; i++)
    {
        packet[0] = i;
        memcpy(packet + 1, i == 3 ? peer : local, 6);
        memcpy(packet + 7, compressed + 1, 4);
        assert(BnepDecode(packet, 11, local, peer, out, &n) == PanEthernet);
        assert(n == 16 && !memcmp(frame, out, n));
    }
    assert(BnepDecode(extension, sizeof(extension), local, peer, out, &n) == PanEthernet);
    assert(n == 16 && !memcmp(frame, out, n));
    for (i = 0; i < 6; ++i)
        assert(BnepDecode(extension, i, local, peer, out, &n) == PanDrop);
    extension[4] = 250;
    assert(BnepDecode(extension, sizeof(extension), local, peer, out, &n) == PanDrop);
}

static void TestPlayer(void)
{
    AVRCP_PLAYER player = {0}, other = {0};
    BTHMINI_MEDIA media = {0};
    UCHAR response[2][AVRCP_VENDOR_HEADER + 9] = {{0}};
    UCHAR params[13] = {0}, out[499], event[5] = {2,0,0,0,0};
    ULONG n;

    assert(AvrcpParameters(&player, 0x31, 15, event, 5, out, sizeof(out)) == 9);
    assert(out[0] == 2 && out[8] == 0xff && player.Pending[1] == 16);
    media.State = 1;
    media.Length[0] = 3;
    memcpy(media.Text[0], "abc", 3);
    AvrcpPublish(&player, &media, response);
    assert(response[1][0] == 0xf2 && response[1][3] == 0x0d && response[1][21] == 1);
    assert(!player.Pending[1] && player.Track == 1 && !other.Track);
    memset(response, 0, sizeof(response));
    media.State = 2;
    AvrcpPublish(&player, &media, response);
    assert(!response[1][12] && player.Track == 1);
    assert(AvrcpParameters(&player, 0x30, 0, NULL, 0, out, sizeof(out)) == 9 && out[8] == 2);
    n = AvrcpParameters(&player, 0x20, 0, params, 9, out, sizeof(out));
    assert(n == 28 && out[0] == 3 && out[6] == 106 && out[8] == 3 && !memcmp(out + 9, "abc", 3));
    params[8] = 1;
    params[12] = 1;
    assert(!AvrcpParameters(&player, 0x20, 0, params, 12, out, sizeof(out)));
    assert(!AvrcpParameters(&player, 0x20, 0, params, 13, out, 11));
    assert(AvrcpParameters(&player, 0x20, 0, params, 13, out, sizeof(out)) == 12 && out[0] == 1);
    params[0] = 1;
    assert(!AvrcpParameters(&player, 0x20, 0, params, 13, out, sizeof(out)));
}

static void TestDualSbc(void)
{
    SBC_ENCODER left, right, reference;
    SHORT pcm[256], silent[256] = {0};
    UCHAR a[SBC_MAX_FRAME_LENGTH], b[SBC_MAX_FRAME_LENGTH], ref[SBC_MAX_FRAME_LENGTH];
    ULONG i, j;
    assert(SbcInitialize(&left, SBC_FREQUENCY_48000, 16, SBC_MODE_STEREO, SBC_ALLOCATION_LOUDNESS, 48));
    assert(SbcInitialize(&right, SBC_FREQUENCY_48000, 16, SBC_MODE_JOINT_STEREO, SBC_ALLOCATION_LOUDNESS, 32));
    reference = left;
    for (j = 0; j < 16; ++j)
    {
        for (i = 0; i < 256; ++i)
            pcm[i] = (SHORT)((i * 193u + j * 537u) & 0x7fff);
        assert(SbcEncodeFrame(&left, pcm, a) == SbcFrameLength(&left));
        assert(SbcEncodeFrame(&right, silent, b) == SbcFrameLength(&right));
        assert(SbcEncodeFrame(&reference, pcm, ref) == SbcFrameLength(&reference));
        assert(!memcmp(a, ref, SbcFrameLength(&left)));
        assert(a[0] == SBC_SYNCWORD && b[0] == SBC_SYNCWORD && a[2] == 48 && b[2] == 32);
    }
}

int main(void)
{
    TestPan();
    TestPlayer();
    TestDualSbc();
    puts("PASS: PAN framing, AVRCP metadata and notifications, isolated SBC streams");
    return 0;
}
