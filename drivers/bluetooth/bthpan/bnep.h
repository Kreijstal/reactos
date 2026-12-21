/* SPDX-License-Identifier: GPL-3.0-or-later
 * Encapsulation for a Bluetooth PAN user connected to an access point.
 * Ethernet addresses are in network byte order throughout.
 */
#pragma once

#define BNEP_PSM 0x000f
#define BNEP_MTU 1691
#define BNEP_FRAME 1514

static const UCHAR BnepSetup[] = {1, 1, 2, 0x11, 0x16, 0x11, 0x15};

typedef enum
{
    PanDrop,
    PanReady,
    PanRefused,
    PanReply,
    PanEthernet
} PAN_ACTION;

/* A general Ethernet packet carries both addresses. This works for
 * broadcast, multicast and forwarded traffic as well as local unicast. */
static ULONG BnepEncode(UCHAR *Out, const UCHAR *Ethernet, ULONG Length)
{
    if (Length < 14 || Length > BNEP_FRAME)
        return 0;
    Out[0] = 0;
    memcpy(Out + 1, Ethernet, Length);
    return 1 + Length;
}

static PAN_ACTION
BnepDecode(const UCHAR *Data, ULONG Size, const UCHAR *Local, const UCHAR *Remote,
           UCHAR *Out, ULONG *Length)
{
    ULONG Pos = 1;
    UCHAR Type, Extension;

    *Length = 0;
    if (!Size || Size > BNEP_MTU)
        return PanDrop;
    Type = Data[0] & 0x7f;
    Extension = Data[0] & 0x80;
    if (Type == 1)
    {
        if (Size < 2)
            return PanDrop;
        switch (Data[1])
        {
            case 2: /* Setup connection response */
                if (Size != 4 || Extension)
                    return PanDrop;
                return Data[2] || Data[3] ? PanRefused : PanReady;
            case 0:
            case 4:
            case 6:
                return PanDrop;
            case 1:
            case 3:
            case 5:
                /* No role reversal or protocol/multicast filtering. */
                Out[0] = 1;
                Out[1] = Data[1] + 1;
                Out[2] = 0;
                Out[3] = Data[1] == 1 ? 4 : 1;
                *Length = 4;
                return PanReply;
            default:
                Out[0] = 1;
                Out[1] = 0;
                Out[2] = Data[1];
                *Length = 3;
                return PanReply;
        }
    }
    if (Type > 4)
        return PanDrop;
    if (Type == 0 || Type == 4)
    {
        if (Size < Pos + 6)
            return PanDrop;
        memcpy(Out, Data + Pos, 6);
        Pos += 6;
    }
    else
        memcpy(Out, Local, 6);
    if (Type == 0 || Type == 3)
    {
        if (Size < Pos + 6)
            return PanDrop;
        memcpy(Out + 6, Data + Pos, 6);
        Pos += 6;
    }
    else
        memcpy(Out + 6, Remote, 6);
    if (Size < Pos + 2)
        return PanDrop;
    memcpy(Out + 12, Data + Pos, 2);
    Pos += 2;
    while (Extension)
    {
        if (Size < Pos + 2 || Data[Pos + 1] > Size - Pos - 2)
            return PanDrop;
        Extension = Data[Pos] & 0x80;
        Pos += 2 + Data[Pos + 1];
    }
    if (Size - Pos > BNEP_FRAME - 14)
        return PanDrop;
    memcpy(Out + 14, Data + Pos, Size - Pos);
    *Length = 14 + Size - Pos;
    return PanEthernet;
}
