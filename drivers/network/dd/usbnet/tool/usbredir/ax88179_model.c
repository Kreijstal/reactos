/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ASIX AX88179 model for QEMU (usbredir)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 *   ax88179_model PORT UDP_QEMU UDP_LOCAL [-v]... [-nolink] [-flap SECONDS]
 *
 * The chip as Linux's ax88179_178a driver sees it: the vendor register
 * requests (MAC registers, PHY through AX_ACCESS_PHY, the SROM engine,
 * EEPROM words and the efuse), the 8-byte interrupt status with
 * AX_INT_PPLS_LINK, the receive aggregate (packets padded to 8 bytes, each
 * with the 2-byte IP alignment header, then the per-packet headers and the
 * trailing rx_hdr), and the 8-byte transmit header with the padding flag.
 *
 * The register file is plain memory except for what the driver depends on:
 * the SROM engine, PHY power and auto-negotiation (link comes up 1.2 s after
 * the PHY is powered or negotiation restarts), PHYSR, the receive enables
 * (AX_RX_CTL_START and AX_MEDIUM_RECEIVE_EN) and the address filter (node
 * ID, broadcast, multicast hash, promiscuous).  What it does not model:
 * USB 3.0 (it attaches at high speed), checksum offload, flow control,
 * the bulk-in aggregation limits of AX_RX_BULKIN_QCTRL, and electrical PHY
 * behaviour.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usbdev.h"

#define AX_ACCESS_MAC           0x01
#define AX_ACCESS_PHY           0x02
#define AX_ACCESS_EEPROM        0x04
#define AX_ACCESS_EFUS          0x05
#define AX_RELOAD_EEPROM_EFUSE  0x06
#define AX_FW_MODE              0x08
#define AX_WRITE_EFUSE_EN       0x09
#define AX_WRITE_EFUSE_DIS      0x0a

#define PHYSICAL_LINK_STATUS    0x02
#define GENERAL_STATUS          0x03
#define AX_SROM_ADDR            0x07
#define AX_SROM_DATA_LOW        0x08
#define AX_SROM_DATA_HIGH       0x09
#define AX_SROM_CMD             0x0a
#define  EEP_RD                 0x04
#define  EEP_BUSY               0x10
#define AX_RX_CTL               0x0b
#define  AX_RX_CTL_START        0x0080
#define  AX_RX_CTL_AP           0x0020
#define  AX_RX_CTL_AM           0x0010
#define  AX_RX_CTL_AB           0x0008
#define  AX_RX_CTL_AMALL        0x0002
#define  AX_RX_CTL_PRO          0x0001
#define AX_NODE_ID              0x10
#define AX_MULFLTARY            0x16
#define AX_MEDIUM_STATUS_MODE   0x22
#define  AX_MEDIUM_RECEIVE_EN   0x100
#define AX_PHYPWR_RSTCTL        0x26
#define  AX_PHYPWR_RSTCTL_IPRL  0x0020

#define AX88179_PHY_ID          0x03
#define MII_BMCR                0x00
#define  BMCR_ANRESTART         0x0200
#define  BMCR_RESET             0x8000
#define  BMCR_PDOWN             0x0800
#define MII_BMSR                0x01
#define GMII_PHY_PHYSR          0x11

#define EP_INTR                 0x81
#define EP_IN                   0x82
#define EP_OUT                  0x03

static const uint8_t DeviceDescriptor[18] =
{
    18, 1, 0x00, 0x02, 0xff, 0xff, 0x00, 64,
    0x95, 0x0b, 0x90, 0x17, 0x00, 0x01, 1, 2, 3, 1
};

#define CONFIG_TOTAL (9 + 9 + 3 * 7)
static const uint8_t ConfigDescriptor[CONFIG_TOTAL] =
{
    9, 2, CONFIG_TOTAL, 0, 1, 1, 0, 0xa0, 124,
    9, 4, 0, 0, 3, 0xff, 0xff, 0x00, 0,
    7, 5, EP_INTR, 3, 8, 0, 11,
    7, 5, EP_IN, 2, 0x00, 0x02, 0,
    7, 5, EP_OUT, 2, 0x00, 0x02, 0,
};

static uint8_t Mac[ETH_ALEN] = { 0x00, 0x0e, 0xc6, 0x88, 0x17, 0x90 };
static uint8_t Regs[256];
static uint16_t Phy[32];
static uint16_t Eeprom[256];
static uint8_t Efuse[64];

static int NoLink, LinkUp;
static double FlapAt;
static uint64_t LinkAtUs, FlapUs;

static unsigned long RegReads, RegWrites, PhyReads, PhyWrites, SromReads, RxFrames,
    RxAggregates, RxFiltered, RxOff, TxFrames, TxBad, TxPadOk, TxNeedsZlp;

static int Option(int argc, char **argv, int i)
{
    if (!strcmp(argv[i], "-nolink"))
        NoLink = 1;
    else if (!strcmp(argv[i], "-flap") && i + 1 < argc)
    {
        FlapAt = atof(argv[i + 1]);
        return 1;
    }
    return 0;
}

static const char *String(int Index)
{
    switch (Index)
    {
    case 1: return "ASIX Elec. Corp.";
    case 2: return "AX88179";
    case 3: return "0000000000179A";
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
    uint32_t Csum;
    int i;

    memcpy(Regs + AX_NODE_ID, Mac, ETH_ALEN);
    Regs[PHYSICAL_LINK_STATUS] = 0x02;          /* AX_USB_HS */
    Regs[GENERAL_STATUS] = 0x04;                /* AX_SECLD */

    /* An EEPROM whose header checksum is good, the LED word 0x42 valid
     * (LED_VALID | LED0 active | LED1 link 1000 | LED2 link 100) and auto
     * detach (word 0x43 bit 8) off. */
    for (i = 0; i < 256; i++)
        Eeprom[i] = 0xffff;
    Eeprom[0] = 0x1515;
    Eeprom[1] = 0x0000;
    Eeprom[2] = 0x0e00;
    Eeprom[3] = 0x88c6;
    Eeprom[4] = 0x9017;
    Csum = (Eeprom[3] & 0xff) + (Eeprom[3] >> 8) + (Eeprom[4] & 0xff) + (Eeprom[4] >> 8);
    Csum = (Csum >> 8) + (Csum & 0xff);
    Eeprom[5] = (uint16_t)(0xff00 | (0xff - Csum));
    Eeprom[0x3c] = 0xffff;
    Eeprom[0x42] = 0x8000 | 0x0001 | 0x0100 | 0x1000;
    Eeprom[0x43] = 0x0000;
    memset(Efuse, 0xff, sizeof(Efuse));

    Phy[MII_BMCR] = 0x1140;
    Phy[MII_BMSR] = 0x7949;
    Phy[2] = 0x001c;
    Phy[3] = 0xc916;
}

static int PhyPowered(void)
{
    return (Get16(Regs + AX_PHYPWR_RSTCTL) & AX_PHYPWR_RSTCTL_IPRL) &&
           !(Phy[MII_BMCR] & BMCR_PDOWN);
}

static void SetLink(int Up)
{
    uint8_t Status[8] = { 0 };

    if (Up == LinkUp)
        return;
    LinkUp = Up;
    Log("ax88179: PHY link %s\n", Up ? "UP (1000 Mbit/s full duplex)" : "DOWN");
    if (Up)
        Put32(Status, 0x00010000);              /* AX_INT_PPLS_LINK */
    IntrReport(EP_INTR, Status, sizeof(Status));
}

/* Negotiation (re)starts: link drops and comes back 1.2 s later. */
static void Renegotiate(const char *Why)
{
    if (Verbose)
        Log("ax88179: auto-negotiation restarts (%s)\n", Why);
    SetLink(0);
    LinkAtUs = NoLink ? 0 : NowUs() + 1200000;
}

static uint16_t PhyRead(int Reg)
{
    switch (Reg)
    {
    case MII_BMSR:
        return (uint16_t)(Phy[MII_BMSR] | (LinkUp ? 0x0024 : 0));
    case GMII_PHY_PHYSR:
        /* GIGA | FULL | LINK */
        return LinkUp ? (0x8000 | 0x2000 | 0x0400) : 0;
    default:
        return Phy[Reg & 31];
    }
}

static void PhyWrite(int Reg, uint16_t v)
{
    Reg &= 31;
    if (Reg == MII_BMCR)
    {
        int Restart = (v & (BMCR_ANRESTART | BMCR_RESET)) != 0;

        Phy[MII_BMCR] = v & ~(BMCR_ANRESTART | BMCR_RESET);
        if (v & BMCR_PDOWN)
        {
            SetLink(0);
            LinkAtUs = 0;
        }
        else if (Restart && PhyPowered())
            Renegotiate("BMCR");
        return;
    }
    Phy[Reg] = v;
}

static void MacWrite(int Reg, const uint8_t *Data, int Length)
{
    int i;
    uint16_t OldPwr = Get16(Regs + AX_PHYPWR_RSTCTL);

    for (i = 0; i < Length && Reg + i < 256; i++)
        Regs[Reg + i] = Data[i];

    if (Reg == AX_SROM_CMD && (Data[0] & EEP_RD))
    {
        uint16_t w = Eeprom[Regs[AX_SROM_ADDR]];

        Regs[AX_SROM_DATA_LOW] = (uint8_t)w;
        Regs[AX_SROM_DATA_HIGH] = (uint8_t)(w >> 8);
        Regs[AX_SROM_CMD] &= ~(EEP_RD | EEP_BUSY);
        SromReads++;
    }
    if (Reg <= AX_PHYPWR_RSTCTL && Reg + Length > AX_PHYPWR_RSTCTL)
    {
        uint16_t Pwr = Get16(Regs + AX_PHYPWR_RSTCTL);

        if (!(Pwr & AX_PHYPWR_RSTCTL_IPRL))
        {
            SetLink(0);
            LinkAtUs = 0;
        }
        else if (!(OldPwr & AX_PHYPWR_RSTCTL_IPRL))
            Renegotiate("PHY powered up");
    }
    if (Verbose > 1)
        Log("ax88179: mac[%02x] <- %d bytes, %02x %02x\n", Reg, Length, Data[0],
            Length > 1 ? Data[1] : 0);
}

static int Control(uint8_t Type, uint8_t Request, uint16_t Value, uint16_t Index,
                   uint16_t Length, const uint8_t *Data, int DataLen, uint8_t *Out)
{
    int In = (Type & 0x80) != 0;

    if ((Type & 0x60) != 0x40)
        return -1;

    if (In)
    {
        memset(Out, 0, Length);
        switch (Request)
        {
        case AX_ACCESS_MAC:
            if (Value + Length > 256)
                return -1;
            RegReads++;
            memcpy(Out, Regs + Value, Length);
            return Length;
        case AX_ACCESS_PHY:
            if (Value != AX88179_PHY_ID || Length != 2)
                return -1;
            PhyReads++;
            Put16(Out, PhyRead(Index));
            return 2;
        case AX_ACCESS_EEPROM:
            if (Length >= 2)
                Put16(Out, Eeprom[Value & 0xff]);
            return Length;
        case AX_ACCESS_EFUS:
            memcpy(Out, Efuse, Length < 64 ? Length : 64);
            return Length;
        case 0x81:      /* USB device control: TX FIFO state, always drained */
            return Length;
        default:
            Log("ax88179: unknown read request %02x value %04x index %04x\n", Request, Value,
                Index);
            return -1;
        }
    }

    switch (Request)
    {
    case AX_ACCESS_MAC:
        if (DataLen < 1 || Value + DataLen > 256)
            return -1;
        RegWrites++;
        MacWrite(Value, Data, DataLen);
        return 0;
    case AX_ACCESS_PHY:
        if (Value != AX88179_PHY_ID || DataLen != 2)
            return -1;
        PhyWrites++;
        PhyWrite(Index, Get16(Data));
        return 0;
    case AX_RELOAD_EEPROM_EFUSE:
    case AX_FW_MODE:
    case AX_WRITE_EFUSE_EN:
    case AX_WRITE_EFUSE_DIS:
        return 0;
    default:
        Log("ax88179: unknown write request %02x value %04x index %04x\n", Request, Value,
            Index);
        return -1;
    }
}

static int ReceiverOn(void)
{
    return (Get16(Regs + AX_RX_CTL) & AX_RX_CTL_START) &&
           (Get16(Regs + AX_MEDIUM_STATUS_MODE) & AX_MEDIUM_RECEIVE_EN) && LinkUp;
}

static int Accept(const uint8_t *Frame)
{
    uint16_t RxCtl = Get16(Regs + AX_RX_CTL);
    static const uint8_t Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    if (RxCtl & AX_RX_CTL_PRO)
        return 1;
    if (!memcmp(Frame, Bcast, 6))
        return (RxCtl & AX_RX_CTL_AB) != 0;
    if (Frame[0] & 1)
    {
        uint32_t Bit;

        if (RxCtl & AX_RX_CTL_AMALL)
            return 1;
        if (!(RxCtl & AX_RX_CTL_AM))
            return 0;
        Bit = EtherCrcBe(Frame, 6) >> 26;
        return (Regs[AX_MULFLTARY + (Bit >> 3)] >> (Bit & 7)) & 1;
    }
    return !memcmp(Frame, Regs + AX_NODE_ID, 6);
}

/* One receive aggregate, laid out as ax88179_rx_fixup() parses it. */
static int BulkIn(uint8_t Endpoint, uint8_t *Buf, int Max)
{
    uint32_t Hdrs[64];
    const uint8_t *Frame;
    int Count = 0, Off = 0, Len, i;

    if (Endpoint != EP_IN || !ReceiverOn())
        return 0;

    while (Count < 64 && (Len = RxPeek(&Frame)) > 0)
    {
        int PktLen = Len + 2, Padded = (PktLen + 7) & ~7;

        if (!Accept(Frame))
        {
            RxFiltered++;
            RxDrop("address filter");
            continue;
        }
        if (Off + Padded + 4 * (Count + 1) + 4 > Max)
            break;
        memset(Buf + Off, 0, Padded);
        memcpy(Buf + Off + 2, Frame, Len);
        Hdrs[Count++] = (uint32_t)PktLen << 16;
        Off += Padded;
        RxPop();
        RxFrames++;
    }
    if (!Count)
        return 0;

    for (i = 0; i < Count; i++)
        Put32(Buf + Off + 4 * i, Hdrs[i]);
    Put32(Buf + Off + 4 * Count, (uint32_t)Count | ((uint32_t)Off << 16));
    RxAggregates++;
    return Off + 4 * Count + 4;
}

/* ax88179_tx_fixup(): one packet per transfer, after an 8-byte header;
 * usbnet adds a pad byte, flagged in the header, when the transfer would
 * otherwise end on a packet boundary. */
static void BulkOut(uint8_t Endpoint, const uint8_t *Data, int Length)
{
    uint32_t Len, Hdr2;
    int Rest;

    if (Endpoint != EP_OUT || Length < 8)
    {
        TxBad++;
        Log("ax88179: bad bulk-out on %02x, %d bytes\n", Endpoint, Length);
        return;
    }
    if (Length % 512 == 0)
    {
        /* On the bus this transfer would not end: the chip would wait for
         * more data and join it to the next one. */
        TxNeedsZlp++;
        Log("ax88179: bulk-out of %d bytes ends on a packet boundary without a short packet\n",
            Length);
    }

    Len = Get32(Data) & 0x1fffff;
    Hdr2 = Get32(Data + 4);
    Rest = Length - 8 - (int)Len;
    if (Len < ETH_HLEN || Len > ETH_FRAME_MAX || Rest < 0)
    {
        TxBad++;
        Log("ax88179: bad transmit header: length %u in a %d-byte transfer\n", Len, Length);
        return;
    }
    if (Rest == 1 && (Hdr2 & 0x80008000) == 0x80008000)
        TxPadOk++;
    else if (Rest != 0)
    {
        TxBad++;
        Log("ax88179: %d stray bytes after a %u-byte packet (header2 %08x)\n", Rest, Len, Hdr2);
    }
    TxFrames++;
    WireTransmit(Data + 8, (int)Len);
}

static void Tick(uint64_t Now)
{
    while (RxPending() && !ReceiverOn())
    {
        RxOff++;
        RxDrop("receiver off");
    }
    if (LinkAtUs && Now >= LinkAtUs)
    {
        LinkAtUs = 0;
        if (PhyPowered())
        {
            SetLink(1);
            if (FlapAt > 0 && !FlapUs)
                FlapUs = Now + (uint64_t)(FlapAt * 1e6);
        }
    }
    if (FlapUs > 1 && Now >= FlapUs)
    {
        FlapUs = 1;     /* once */
        Log("ax88179: cable pulled for 3 s (-flap)\n");
        SetLink(0);
        LinkAtUs = Now + 3000000;
    }
}

static void Stats(void)
{
    Log("ax88179: reg rd %lu wr %lu | phy rd %lu wr %lu | srom %lu | rx ctl %04x medium %04x "
        "| rx frames %lu in %lu aggregates, filtered %lu, receiver off %lu | tx frames %lu "
        "pad-ok %lu bad %lu no-zlp %lu | link %s\n",
        RegReads, RegWrites, PhyReads, PhyWrites, SromReads, Get16(Regs + AX_RX_CTL),
        Get16(Regs + AX_MEDIUM_STATUS_MODE), RxFrames, RxAggregates, RxFiltered, RxOff,
        TxFrames, TxPadOk, TxBad, TxNeedsZlp, LinkUp ? "up" : "down");
}

static const MODEL Ax88179 =
{
    "AX88179",
    DeviceDescriptor,
    GetConfig,
    String,
    Option,
    Init,
    NULL,
    Control,
    BulkOut,
    BulkIn,
    Tick,
    Stats,
    NULL,
};

int main(int argc, char **argv)
{
    return UsbDevMain(&Ax88179, argc, argv);
}
