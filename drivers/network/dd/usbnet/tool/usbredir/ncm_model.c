/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     A generic CDC-NCM adapter model for QEMU (usbredir)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 *   ncm_model PORT UDP_QEMU UDP_LOCAL [-v]...
 *
 * A USB CDC Network Control Model device as the CDC NCM 1.0 specification
 * and Linux's cdc_ncm describe it, with an ID (pid.codes test VID/PID
 * 1209:0001) that no vendor table knows, so only the class match can bind
 * it: device class 02, one configuration, a communication interface
 * 02/0D/00 with the Header, Union, Ethernet Networking and NCM functional
 * descriptors and an interrupt endpoint, and a data interface 0A/00/01
 * whose alternate setting 1 has the bulk pair.
 *
 * Class requests: GET_NTB_PARAMETERS (NTB16 and NTB32 offered, 64 KiB
 * input NTBs, so the host has to shrink them with SET_NTB_INPUT_SIZE),
 * SET_NTB_FORMAT, SET_CRC_MODE, SET/GET_NTB_INPUT_SIZE and
 * SET_ETHERNET_PACKET_FILTER.  Selecting alternate setting 1 of the data
 * interface connects: SPEED_CHANGE then NETWORK_CONNECTION go out on the
 * interrupt pipe.  Bulk-in is NTB16 (NTH16, one NDP16, the datagrams at the
 * 4-byte divisor), as many queued frames as fit the input size; bulk-out
 * NTB16s are parsed and checked (signatures, lengths, NDP alignment, that
 * wBlockLength covers the transfer, and that no transfer ends on a packet
 * boundary without a short packet).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usbdev.h"

#define EP_INTR     0x81
#define EP_IN       0x82
#define EP_OUT      0x03

#define USB_CDC_SET_ETHERNET_PACKET_FILTER  0x43
#define USB_CDC_GET_NTB_PARAMETERS          0x80
#define USB_CDC_GET_NTB_FORMAT              0x83
#define USB_CDC_SET_NTB_FORMAT              0x84
#define USB_CDC_GET_NTB_INPUT_SIZE          0x85
#define USB_CDC_SET_NTB_INPUT_SIZE          0x86
#define USB_CDC_GET_CRC_MODE                0x89
#define USB_CDC_SET_CRC_MODE                0x8a

#define NTH16_SIGN  0x484d434e      /* "NCMH" */
#define NDP16_SIGN  0x304d434e      /* "NCM0" */
#define IN_MAX      65536
#define OUT_MAX     16384

static const uint8_t DeviceDescriptor[18] =
{
    18, 1, 0x00, 0x02, 0x02, 0x00, 0x00, 64,
    0x09, 0x12, 0x01, 0x00, 0x00, 0x01, 1, 2, 3, 1
};

#define CONFIG_TOTAL (9 + 9 + 5 + 5 + 13 + 6 + 7 + 9 + 9 + 7 + 7)
static const uint8_t ConfigDescriptor[CONFIG_TOTAL] =
{
    9, 2, CONFIG_TOTAL, 0, 2, 1, 0, 0x80, 50,
    9, 4, 0, 0, 1, 0x02, 0x0d, 0x00, 0,
    5, 0x24, 0x00, 0x10, 0x01,                          /* Header 1.10 */
    5, 0x24, 0x06, 0, 1,                                /* Union 0 -> 1 */
    13, 0x24, 0x0f, 4, 0, 0, 0, 0, 0xea, 0x05, 0, 0, 0, /* Ethernet, MAC in string 4 */
    6, 0x24, 0x1a, 0x00, 0x01, 0x11,                    /* NCM 1.0: filter, CRC mode */
    7, 5, EP_INTR, 3, 16, 0, 9,
    9, 4, 1, 0, 0, 0x0a, 0x00, 0x01, 0,
    9, 4, 1, 1, 2, 0x0a, 0x00, 0x01, 0,
    7, 5, EP_IN, 2, 0x00, 0x02, 0,
    7, 5, EP_OUT, 2, 0x00, 0x02, 0,
};

static const uint8_t Mac[ETH_ALEN] = { 0x02, 0x1a, 0x11, 0x00, 0x00, 0x01 };
static char MacString[13];

static int Configured, DataAlt, Connected, Ntb32, CrcMode;
static uint16_t Filter = 0x0e;      /* directed, broadcast, all multicast */
static uint32_t InSize = IN_MAX;
static uint16_t Sequence;

static unsigned long ParamReads, InSizeSets, FilterSets, RxFrames, RxNtbs, RxFiltered, RxOff,
    TxFrames, TxNtbs, TxBad, TxNeedsZlp, TxShortBlock;

static const char *String(int Index)
{
    switch (Index)
    {
    case 1: return "ReactOS";
    case 2: return "CDC NCM test adapter";
    case 3: return "NCM0001";
    case 4: return MacString;
    default: return NULL;
    }
}

static int GetConfig(int Index, const uint8_t **Data)
{
    if (Index != 0)
        return -1;
    *Data = ConfigDescriptor;
    return sizeof(ConfigDescriptor);
}

static void Init(void)
{
    int i;

    for (i = 0; i < 6; i++)
        sprintf(MacString + 2 * i, "%02X", Mac[i]);
}

static void SetConfiguration(int Value)
{
    Configured = Value;
    DataAlt = 0;
    Connected = 0;
}

static void SetInterface(int Interface, int Alt)
{
    uint8_t n[16];

    if (Interface != 1)
        return;
    DataAlt = Alt;
    if (Alt == 1 && !Connected)
    {
        /* SPEED_CHANGE: 1 Gbit/s both ways, then NETWORK_CONNECTION up */
        memset(n, 0, sizeof(n));
        n[0] = 0xa1; n[1] = 0x2a; Put16(n + 4, 0); Put16(n + 6, 8);
        Put32(n + 8, 1000000000u); Put32(n + 12, 1000000000u);
        IntrReport(EP_INTR, n, 16);
        memset(n, 0, 8);
        n[0] = 0xa1; n[1] = 0x00; Put16(n + 2, 1); Put16(n + 4, 0);
        IntrReport(EP_INTR, n, 8);
        Connected = 1;
        Log("ncm: data interface active, connection reported\n");
    }
    else if (Alt == 0 && Connected)
    {
        Connected = 0;
        Log("ncm: data interface reset to alternate setting 0\n");
    }
}

static int Control(uint8_t Type, uint8_t Request, uint16_t Value, uint16_t Index,
                   uint16_t Length, const uint8_t *Data, int DataLen, uint8_t *Out)
{
    if ((Type & 0x7f) != 0x21 || (Index & 0xff) != 0)
    {
        Log("ncm: unknown request %02x/%02x value %04x index %04x\n", Type, Request, Value,
            Index);
        return -1;
    }

    switch (Request)
    {
    case USB_CDC_GET_NTB_PARAMETERS:
        memset(Out, 0, 28);
        Put16(Out + 0, 28);
        Put16(Out + 2, 0x0003);             /* NTB16 and NTB32 */
        Put32(Out + 4, IN_MAX);
        Put16(Out + 8, 4);                  /* wNdpInDivisor */
        Put16(Out + 10, 0);
        Put16(Out + 12, 4);                 /* wNdpInAlignment */
        Put32(Out + 16, OUT_MAX);
        Put16(Out + 20, 4);                 /* wNdpOutDivisor */
        Put16(Out + 22, 0);
        Put16(Out + 24, 4);                 /* wNdpOutAlignment */
        Put16(Out + 26, 0);
        ParamReads++;
        return 28;
    case USB_CDC_SET_NTB_FORMAT:
        if (DataAlt != 0)
            return -1;      /* only allowed while the data interface is idle */
        Ntb32 = Value == 1;
        Log("ncm: NTB format %s\n", Ntb32 ? "NTB32" : "NTB16");
        return 0;
    case USB_CDC_GET_NTB_FORMAT:
        Put16(Out, (uint16_t)Ntb32);
        return 2;
    case USB_CDC_SET_CRC_MODE:
        CrcMode = Value;
        Log("ncm: CRC mode %u\n", Value);
        return 0;
    case USB_CDC_GET_CRC_MODE:
        Put16(Out, (uint16_t)CrcMode);
        return 2;
    case USB_CDC_SET_NTB_INPUT_SIZE:
        if (DataLen < 4)
            return -1;
        if (Get32(Data) < 2048 || Get32(Data) > IN_MAX)
            return -1;
        InSize = Get32(Data);
        InSizeSets++;
        Log("ncm: NTB input size %u\n", InSize);
        return 0;
    case USB_CDC_GET_NTB_INPUT_SIZE:
        Put32(Out, InSize);
        return 4;
    case USB_CDC_SET_ETHERNET_PACKET_FILTER:
        Filter = Value;
        FilterSets++;
        Log("ncm: packet filter 0x%02x\n", Filter);
        return 0;
    default:
        Log("ncm: unsupported class request %02x\n", Request);
        return -1;
    }
}

static int Accept(const uint8_t *Frame)
{
    static const uint8_t Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    if (Filter & 0x01)
        return 1;
    if (!memcmp(Frame, Bcast, 6))
        return (Filter & 0x08) != 0;
    if (Frame[0] & 1)
        return (Filter & 0x12) != 0;
    return (Filter & 0x04) && !memcmp(Frame, Mac, 6);
}

static int ReceiverOn(void)
{
    return Configured && DataAlt == 1;
}

/* One NTB16: NTH16, the NDP16 right behind it, then the datagrams. */
static int BulkIn(uint8_t Endpoint, uint8_t *Buf, int Max)
{
    const uint8_t *Frame;
    int Len, Count = 0, Off, Ndp = 12, MaxFrames = 32, i;
    uint16_t Index[32], Size[32];

    if (Endpoint != EP_IN || !ReceiverOn() || Ntb32)
        return 0;
    if (Max > (int)InSize)
        Max = (int)InSize;

    /* The datagrams start behind an NDP with room for MaxFrames entries. */
    Off = Ndp + 8 + 4 * (MaxFrames + 1);
    while (Count < MaxFrames && (Len = RxPeek(&Frame)) > 0)
    {
        if (!Accept(Frame))
        {
            RxFiltered++;
            RxDrop("packet filter");
            continue;
        }
        Off = (Off + 3) & ~3;
        if (Off + Len > Max)
            break;
        memcpy(Buf + Off, Frame, Len);
        Index[Count] = (uint16_t)Off;
        Size[Count] = (uint16_t)Len;
        Count++;
        Off += Len;
        RxPop();
        RxFrames++;
    }
    if (!Count)
        return 0;

    Put32(Buf, NTH16_SIGN);
    Put16(Buf + 4, 12);
    Put16(Buf + 6, Sequence++);
    Put16(Buf + 8, (uint16_t)Off);
    Put16(Buf + 10, (uint16_t)Ndp);
    Put32(Buf + Ndp, NDP16_SIGN);
    Put16(Buf + Ndp + 4, (uint16_t)(8 + 4 * (Count + 1)));
    Put16(Buf + Ndp + 6, 0);
    for (i = 0; i < Count; i++)
    {
        Put16(Buf + Ndp + 8 + 4 * i, Index[i]);
        Put16(Buf + Ndp + 10 + 4 * i, Size[i]);
    }
    /* the terminating entry and the unused ones */
    memset(Buf + Ndp + 8 + 4 * Count, 0, 4 * (MaxFrames + 1 - Count));
    RxNtbs++;
    return Off;
}

static void BulkOut(uint8_t Endpoint, const uint8_t *Data, int Length)
{
    int Block, Ndp, NdpLen, i;

    if (Endpoint != EP_OUT || DataAlt != 1)
    {
        TxBad++;
        Log("ncm: bulk-out on %02x with the data interface at alternate setting %d\n",
            Endpoint, DataAlt);
        return;
    }
    TxNtbs++;
    if (Length % 512 == 0)
    {
        TxNeedsZlp++;
        Log("ncm: %d-byte NTB ends on a packet boundary without a short packet\n", Length);
    }
    if (Length < 12 || Get32(Data) != NTH16_SIGN || Get16(Data + 4) != 12)
    {
        TxBad++;
        Log("ncm: bad NTH16 in a %d-byte transfer\n", Length);
        return;
    }
    Block = Get16(Data + 8);
    Ndp = Get16(Data + 10);
    if (Block != Length)
    {
        TxShortBlock++;
        Log("ncm: wBlockLength %d in a %d-byte transfer\n", Block, Length);
    }
    if (Block > Length || Block > OUT_MAX || (Ndp & 3) || Ndp < 12 || Ndp + 16 > Block ||
        Get32(Data + Ndp) != NDP16_SIGN)
    {
        TxBad++;
        Log("ncm: bad NDP16 at %d of a %d-byte NTB\n", Ndp, Block);
        return;
    }
    NdpLen = Get16(Data + Ndp + 4);
    if (NdpLen < 16 || (NdpLen & 3) || Ndp + NdpLen > Block || Get16(Data + Ndp + 6) != 0)
    {
        TxBad++;
        Log("ncm: bad NDP16 length %d\n", NdpLen);
        return;
    }
    for (i = 0; 8 + 4 * i + 4 <= NdpLen; i++)
    {
        int Off = Get16(Data + Ndp + 8 + 4 * i), Len = Get16(Data + Ndp + 10 + 4 * i);

        if (Off == 0 || Len == 0)
            break;
        if ((Off & 3) || Off + Len > Block || Len < ETH_HLEN || Len > ETH_FRAME_MAX)
        {
            TxBad++;
            Log("ncm: bad datagram pointer %d/%d\n", Off, Len);
            continue;
        }
        WireTransmit(Data + Off, Len);
        TxFrames++;
    }
}

static void Tick(uint64_t Now)
{
    while (RxPending() && !ReceiverOn())
    {
        RxOff++;
        RxDrop("data interface idle");
    }
}

static void Stats(void)
{
    Log("ncm: parameters read %lu, input size %u (set %lu), filter 0x%02x (set %lu), %s | "
        "rx frames %lu in %lu NTBs, filtered %lu, idle %lu | tx frames %lu in %lu NTBs, bad "
        "%lu, short block %lu, no-zlp %lu\n",
        ParamReads, InSize, InSizeSets, Filter, FilterSets, Ntb32 ? "NTB32" : "NTB16",
        RxFrames, RxNtbs, RxFiltered, RxOff, TxFrames, TxNtbs, TxBad, TxShortBlock,
        TxNeedsZlp);
}

static const MODEL Ncm =
{
    "CDC-NCM",
    DeviceDescriptor,
    GetConfig,
    String,
    NULL,
    Init,
    SetConfiguration,
    Control,
    BulkOut,
    BulkIn,
    Tick,
    Stats,
    SetInterface,
};

int main(int argc, char **argv)
{
    return UsbDevMain(&Ncm, argc, argv);
}
