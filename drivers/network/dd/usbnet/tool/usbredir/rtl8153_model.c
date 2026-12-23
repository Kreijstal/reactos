/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Realtek RTL8153 model for QEMU (usbredir)
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 *   rtl8153_model PORT UDP_QEMU UDP_LOCAL [-v]... [-ver 0x5c20] [-nolink]
 *                 [-flap SECONDS]
 *
 * The chip as Linux's r8152 driver sees it.  Like the real part it has two
 * configurations: 1 is Realtek's vendor interface (bulk in 0x81, bulk out
 * 0x02, interrupt 0x83), 2 is CDC-ECM; only the vendor one is modelled
 * behind its descriptors, which is what r8152 (and usbnet.sys) select.
 *
 * Registers: the OCP request (0x05) reads and writes the PLA (index 0x0100)
 * and USB (index 0x0000) register spaces with the byte enables of the low
 * index byte; PLA 0xb000-0xbfff is the PHY OCP window at the base set in
 * PLA_OCP_GPHY_BASE, which holds the MII registers at 0xa400, the PHY
 * status, the SRAM port and the patch request handshake.  The version is
 * PLA_TCR1 (VER_05, 0x5c20, unless -ver says otherwise).  Behaviour the
 * driver waits for: CR_RST self-clears, AUTOLOAD_DONE, LINK_LIST_READY,
 * the FIFO and TX empty bits, PHY_STAT_LAN_ON, PATCH_READY following
 * PATCH_REQUEST, BMCR reset/restart self-clearing.  Link comes up 1.2 s
 * after auto-negotiation restarts and is reported in PLA_PHYSTATUS and as
 * INTR_LINK on the interrupt pipe.
 *
 * Receive needs CR_RE, RXDY_GATED_EN clear in PLA_MISC_1 and passes the
 * PLA_RCR filter (all/physical/multicast hash in PLA_MAR/broadcast); frames
 * go out in rx_desc aggregates, 24-byte descriptor, length with the FCS,
 * 8-byte aligned.  Transmit needs CR_TE and takes tx_desc aggregates with
 * TX_FS | TX_LS, 4-byte aligned.  Not modelled: USB 3.0, firmware patches
 * (the PHY patch handshake answers but nothing is patched), checksum
 * offload, VLAN, power management (U1/U2, UPS, LPM), and the PHY itself
 * beyond the link.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "usbdev.h"

#define MCU_TYPE_PLA        0x0100
#define MCU_TYPE_USB        0x0000

#define PLA_IDR             0xc000
#define PLA_RCR             0xc010
#define  RCR_AAP            0x01
#define  RCR_APM            0x02
#define  RCR_AM             0x04
#define  RCR_AB             0x08
#define PLA_MAR             0xcd00
#define PLA_BACKUP          0xd000
#define PLA_BOOT_CTRL       0xe004
#define  AUTOLOAD_DONE      0x0002
#define PLA_TCR0            0xe610
#define  TCR0_TX_EMPTY      0x0800
#define PLA_TCR1            0xe612
#define  VERSION_MASK       0x7cf0
#define PLA_CR              0xe813
#define  CR_RST             0x10
#define  CR_RE              0x08
#define  CR_TE              0x04
#define PLA_OOB_CTRL        0xe84f
#define  LINK_LIST_READY    0x02
#define  FIFO_EMPTY         0x30
#define PLA_MISC_1          0xe85a
#define  RXDY_GATED_EN      0x0008
#define PLA_OCP_GPHY_BASE   0xe86c
#define PLA_PHYSTATUS       0xe908

#define OCP_BASE_MII        0xa400
#define  BMCR_RESET         0x8000
#define  BMCR_PDOWN         0x0800
#define  BMCR_ANRESTART     0x0200
#define OCP_PHY_STATUS      0xa420
#define  PHY_STAT_LAN_ON    3
#define OCP_SRAM_ADDR       0xa436
#define OCP_SRAM_DATA       0xa438
#define OCP_PHY_PATCH_STAT  0xb800
#define  PATCH_READY        0x0040
#define OCP_PHY_PATCH_CMD   0xb820
#define  PATCH_REQUEST      0x0010

#define INTR_LINK           0x0004
#define RX_DESC_SIZE        24
#define TX_DESC_SIZE        8
#define TX_FS               0x80000000u
#define TX_LS               0x40000000u
#define TX_LEN_MAX          0x3ffff

#define EP_IN               0x81
#define EP_OUT              0x02
#define EP_INTR             0x83

static const uint8_t DeviceDescriptor[18] =
{
    18, 1, 0x10, 0x02, 0x00, 0x00, 0x00, 64,
    0xda, 0x0b, 0x53, 0x81, 0x00, 0x30, 1, 2, 6, 2
};

#define CONFIG1_TOTAL (9 + 9 + 3 * 7)
static const uint8_t Config1[CONFIG1_TOTAL] =
{
    9, 2, CONFIG1_TOTAL, 0, 1, 1, 0, 0xa0, 50,
    9, 4, 0, 0, 3, 0xff, 0xff, 0x00, 0,
    7, 5, EP_IN, 2, 0x00, 0x02, 0,
    7, 5, EP_OUT, 2, 0x00, 0x02, 0,
    7, 5, EP_INTR, 3, 2, 0, 8,
};

#define CONFIG2_TOTAL (9 + 9 + 5 + 5 + 13 + 7 + 9 + 9 + 7 + 7)
static const uint8_t Config2[CONFIG2_TOTAL] =
{
    9, 2, CONFIG2_TOTAL, 0, 2, 2, 0, 0xa0, 50,
    9, 4, 0, 0, 1, 0x02, 0x06, 0x00, 5,
    5, 0x24, 0x00, 0x10, 0x01,
    5, 0x24, 0x06, 0, 1,
    13, 0x24, 0x0f, 3, 0, 0, 0, 0, 0xea, 0x05, 0, 0, 0,
    7, 5, EP_INTR, 3, 16, 0, 8,
    9, 4, 1, 0, 0, 0x0a, 0x00, 0x00, 0,
    9, 4, 1, 1, 2, 0x0a, 0x00, 0x00, 0,
    7, 5, EP_IN, 2, 0x00, 0x02, 0,
    7, 5, EP_OUT, 2, 0x00, 0x02, 0,
};

static uint8_t Mac[ETH_ALEN] = { 0x00, 0xe0, 0x4c, 0x68, 0x81, 0x53 };
static char MacString[13];
static uint8_t Pla[65536], Usb[65536];
static uint16_t PhyOcp[32768];      /* by address / 2 */
static uint16_t Sram[32768];
static uint16_t SramAddr;
static uint16_t Version = 0x5c20;
static int Config;

static int NoLink, LinkUp;
static double FlapAt;
static uint64_t LinkAtUs, FlapUs;

static unsigned long Reads, Writes, PhyReads, PhyWrites, RxFrames, RxAggregates, RxFiltered,
    RxOff, TxFrames, TxAggregates, TxBad, TxOff, Resets;

static int Option(int argc, char **argv, int i)
{
    if (!strcmp(argv[i], "-nolink"))
        NoLink = 1;
    else if (!strcmp(argv[i], "-ver") && i + 1 < argc)
    {
        Version = (uint16_t)strtoul(argv[i + 1], NULL, 0);
        return 1;
    }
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
    case 1: return "Realtek";
    case 2: return "USB 10/100/1000 LAN";
    case 3: return MacString;
    case 5: return "CDC Communications Control";
    case 6: return "000001";
    default: return NULL;
    }
}

static int GetConfig(int Index, const uint8_t **Data)
{
    if (Index == 0)
    {
        *Data = Config1;
        return sizeof(Config1);
    }
    if (Index == 1)
    {
        *Data = Config2;
        return sizeof(Config2);
    }
    return -1;
}

static void SetConfiguration(int Value)
{
    Config = Value;
    if (Value == 2)
        Log("rtl8153: WARNING: the host selected the CDC-ECM configuration, which this model "
            "does not implement\n");
}

static void Init(void)
{
    int i;

    for (i = 0; i < 6; i++)
        sprintf(MacString + 2 * i, "%02X", Mac[i]);
    memcpy(Pla + PLA_IDR, Mac, ETH_ALEN);
    memcpy(Pla + PLA_BACKUP, Mac, ETH_ALEN);
    Put16(Pla + PLA_TCR1, Version);
    Put16(Pla + PLA_TCR0, TCR0_TX_EMPTY);
    Put16(Pla + PLA_BOOT_CTRL, AUTOLOAD_DONE);
    Pla[PLA_OOB_CTRL] = LINK_LIST_READY | FIFO_EMPTY;
    Put16(Pla + PLA_MISC_1, RXDY_GATED_EN);
    Put16(Pla + 0xe000, 0x0100);    /* ALDPS off acknowledged */
    PhyOcp[OCP_BASE_MII / 2 + 0] = 0x1140;
    PhyOcp[OCP_BASE_MII / 2 + 1] = 0x7949;
    PhyOcp[OCP_BASE_MII / 2 + 2] = 0x001c;
    PhyOcp[OCP_BASE_MII / 2 + 3] = 0xc800;
    PhyOcp[OCP_PHY_STATUS / 2] = PHY_STAT_LAN_ON;
    Log("rtl8153: version 0x%04x, MAC %02x:%02x:%02x:%02x:%02x:%02x\n", Version, Mac[0],
        Mac[1], Mac[2], Mac[3], Mac[4], Mac[5]);
}

static void SetLink(int Up)
{
    uint8_t Intr[2] = { 0, 0 };

    if (Up == LinkUp)
        return;
    LinkUp = Up;
    Pla[PLA_PHYSTATUS] = Up ? (0x02 | 0x01 | 0x10) : 0;     /* LINK | FULL | 1000 */
    Log("rtl8153: PHY link %s\n", Up ? "UP (1000 Mbit/s full duplex)" : "DOWN");
    if (Up)
        Put16(Intr, INTR_LINK);
    IntrReport(EP_INTR, Intr, sizeof(Intr));
}

static uint16_t PhyRead(uint16_t Addr)
{
    uint16_t v;

    PhyReads++;
    switch (Addr)
    {
    case OCP_BASE_MII + 2:                      /* BMSR */
        return (uint16_t)(PhyOcp[Addr / 2] | (LinkUp ? 0x0024 : 0));
    case OCP_SRAM_DATA:
        v = Sram[SramAddr / 2];
        SramAddr += 2;
        return v;
    case OCP_PHY_STATUS:
        return PHY_STAT_LAN_ON;
    default:
        return PhyOcp[Addr / 2];
    }
}

static void PhyWrite(uint16_t Addr, uint16_t v)
{
    PhyWrites++;
    switch (Addr)
    {
    case OCP_BASE_MII:                          /* BMCR */
        PhyOcp[Addr / 2] = v & ~(BMCR_RESET | BMCR_ANRESTART);
        if (v & BMCR_PDOWN)
        {
            SetLink(0);
            LinkAtUs = 0;
        }
        else if (v & (BMCR_RESET | BMCR_ANRESTART))
        {
            if (Verbose)
                Log("rtl8153: auto-negotiation restarts\n");
            SetLink(0);
            LinkAtUs = NoLink ? 0 : NowUs() + 1200000;
        }
        return;
    case OCP_SRAM_ADDR:
        SramAddr = v;
        break;
    case OCP_SRAM_DATA:
        Sram[SramAddr / 2] = v;
        SramAddr += 2;
        return;
    case OCP_PHY_PATCH_CMD:
        if (v & PATCH_REQUEST)
            PhyOcp[OCP_PHY_PATCH_STAT / 2] |= PATCH_READY;
        else
            PhyOcp[OCP_PHY_PATCH_STAT / 2] &= ~PATCH_READY;
        break;
    case OCP_PHY_STATUS:
        return;
    }
    PhyOcp[Addr / 2] = v;
}

static uint16_t PhyBase(void)
{
    return Get16(Pla + PLA_OCP_GPHY_BASE) & 0xf000;
}

static uint8_t PlaReadByte(uint32_t Addr)
{
    if (Addr >= 0xb000 && Addr < 0xc000)
    {
        uint16_t PhyAddr = (uint16_t)(PhyBase() | (Addr & 0x0ffe));
        uint16_t w = PhyRead(PhyAddr);
        if (Addr & 1)
            PhyReads--;     /* counted once per word */
        return (Addr & 1) ? (uint8_t)(w >> 8) : (uint8_t)w;
    }
    return Pla[Addr];
}

static int Control(uint8_t Type, uint8_t Request, uint16_t Value, uint16_t Index,
                   uint16_t Length, const uint8_t *Data, int DataLen, uint8_t *Out)
{
    uint16_t McuType = Index & 0xff00;
    uint8_t *Space = McuType == MCU_TYPE_PLA ? Pla : Usb;
    int In = (Type & 0x80) != 0;
    uint32_t i;

    if ((Type & 0x60) != 0x40 || Request != 0x05 || (McuType != MCU_TYPE_PLA &&
                                                     McuType != MCU_TYPE_USB))
    {
        Log("rtl8153: unknown request %02x/%02x value %04x index %04x\n", Type, Request, Value,
            Index);
        return -1;
    }
    if ((Value & 3) || (uint32_t)Value + (In ? Length : DataLen) > 0x10000)
        return -1;

    if (In)
    {
        Reads++;
        if (McuType == MCU_TYPE_PLA && Value >= 0xb000 && Value < 0xc000)
        {
            /* Whole PHY words through the window. */
            for (i = 0; i + 1 < Length; i += 2)
                Put16(Out + i, PhyRead((uint16_t)(PhyBase() | ((Value + i) & 0x0ffe))));
            return Length;
        }
        for (i = 0; i < Length; i++)
            Out[i] = McuType == MCU_TYPE_PLA ? PlaReadByte(Value + i) : Usb[Value + i];
        return Length;
    }

    Writes++;
    {
        uint8_t ByteEn = Index & 0xff;
        uint8_t Mask = ByteEn == 0xff ? 0xf : (ByteEn & 0x0f);
        uint8_t OldCr = Pla[PLA_CR];

        if (ByteEn != 0xff && DataLen != 4)
            return -1;

        if (McuType == MCU_TYPE_PLA && Value >= 0xb000 && Value < 0xc000)
        {
            /* The PHY window takes 16-bit words with both bytes enabled. */
            for (i = 0; i + 1 < (uint32_t)DataLen; i += 2)
            {
                unsigned Lane = (Value + i) & 3;

                if (ByteEn != 0xff && ((Mask >> Lane) & 3) != 3)
                    continue;
                PhyWrite((uint16_t)(PhyBase() | ((Value + i) & 0x0ffe)), Get16(Data + i));
            }
            return 0;
        }

        for (i = 0; i < (uint32_t)DataLen; i++)
            if (ByteEn == 0xff || (Mask >> ((Value + i) & 3)) & 1)
                Space[Value + i] = Data[i];

        if (McuType != MCU_TYPE_PLA)
            return 0;

        /* Read-only and self-clearing PLA bits. */
        Put16(Pla + PLA_TCR1, (uint16_t)((Get16(Pla + PLA_TCR1) & ~VERSION_MASK) | Version));
        Pla[PLA_TCR0 + 1] |= TCR0_TX_EMPTY >> 8;
        Pla[PLA_BOOT_CTRL] |= AUTOLOAD_DONE;
        Pla[PLA_OOB_CTRL] |= LINK_LIST_READY | FIFO_EMPTY;
        Pla[PLA_PHYSTATUS] = LinkUp ? (0x02 | 0x01 | 0x10) : 0;
        Pla[0xe001] |= 0x01;
        if (Pla[PLA_CR] & CR_RST)
        {
            Pla[PLA_CR] = 0;
            Resets++;
            if (Verbose)
                Log("rtl8153: CR_RST\n");
        }
        if ((Pla[PLA_CR] ^ OldCr) & (CR_RE | CR_TE))
            Log("rtl8153: receiver %s, transmitter %s\n", Pla[PLA_CR] & CR_RE ? "on" : "off",
                Pla[PLA_CR] & CR_TE ? "on" : "off");
        if (Verbose > 2)
            Log("rtl8153: pla[%04x] <- %d bytes en %02x\n", Value, DataLen, ByteEn);
    }
    return 0;
}

static int ReceiverOn(void)
{
    return Config == 1 && LinkUp && (Pla[PLA_CR] & CR_RE) &&
           !(Get16(Pla + PLA_MISC_1) & RXDY_GATED_EN);
}

static int Accept(const uint8_t *Frame)
{
    uint32_t Rcr = Get32(Pla + PLA_RCR);
    static const uint8_t Bcast[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

    if (Rcr & RCR_AAP)
        return 1;
    if (!memcmp(Frame, Bcast, 6))
        return (Rcr & RCR_AB) != 0;
    if (Frame[0] & 1)
    {
        /* PLA_MAR holds mc_filter[1] then mc_filter[0], each swab32()ed
         * and stored little-endian: big-endian words, high word first. */
        uint32_t Bit = EtherCrcBe(Frame, 6) >> 26, Word = Bit >> 5, Inner = Bit & 31;
        unsigned Byte = (Word == 1 ? 0 : 4) + (3 - Inner / 8);

        if (!(Rcr & RCR_AM))
            return 0;
        return (Pla[PLA_MAR + Byte] >> (Inner % 8)) & 1;
    }
    return (Rcr & RCR_APM) && !memcmp(Frame, Pla + PLA_IDR, 6);
}

static int BulkIn(uint8_t Endpoint, uint8_t *Buf, int Max)
{
    const uint8_t *Frame;
    int Off = 0, Len, Count = 0;

    if (Endpoint != EP_IN || !ReceiverOn())
        return 0;

    while ((Len = RxPeek(&Frame)) > 0)
    {
        int Need = RX_DESC_SIZE + Len + 4;
        uint32_t Fcs;

        if (!Accept(Frame))
        {
            RxFiltered++;
            RxDrop("address filter");
            continue;
        }
        if (Off + Need > Max)
            break;
        memset(Buf + Off, 0, RX_DESC_SIZE);
        Put32(Buf + Off, (uint32_t)(Len + 4));
        memcpy(Buf + Off + RX_DESC_SIZE, Frame, Len);
        Fcs = EtherCrcLe(Frame, Len);
        Put32(Buf + Off + RX_DESC_SIZE + Len, Fcs);
        Off += Need;
        RxPop();
        RxFrames++;
        Count++;
        /* rx_agg_align(): the next descriptor is 8-byte aligned */
        if (((Off + 7) & ~7) > Max)
            break;
        memset(Buf + Off, 0, ((Off + 7) & ~7) - Off);
        Off = (Off + 7) & ~7;
    }
    if (!Count)
        return 0;
    RxAggregates++;
    return Off;
}

static void BulkOut(uint8_t Endpoint, const uint8_t *Data, int Length)
{
    int Off = 0;

    if (Endpoint != EP_OUT || Config != 1)
    {
        TxBad++;
        Log("rtl8153: bulk-out on %02x in configuration %d\n", Endpoint, Config);
        return;
    }
    if (!(Pla[PLA_CR] & CR_TE))
    {
        TxOff++;
        Log("rtl8153: %d bytes sent with the transmitter off, dropped\n", Length);
        return;
    }
    TxAggregates++;
    while (Off + TX_DESC_SIZE <= Length)
    {
        uint32_t Opts1 = Get32(Data + Off);
        uint32_t Len = Opts1 & TX_LEN_MAX;

        if ((Opts1 & (TX_FS | TX_LS)) != (TX_FS | TX_LS) || Len < ETH_HLEN ||
            Len > ETH_FRAME_MAX || Off + TX_DESC_SIZE + (int)Len > Length)
        {
            TxBad++;
            Log("rtl8153: bad tx_desc at %d of %d: opts1 %08x opts2 %08x\n", Off, Length,
                Opts1, Get32(Data + Off + 4));
            return;
        }
        WireTransmit(Data + Off + TX_DESC_SIZE, (int)Len);
        TxFrames++;
        Off = (Off + TX_DESC_SIZE + (int)Len + 3) & ~3;     /* TX_ALIGN */
    }
    if (Off < Length && Length - Off >= TX_DESC_SIZE)
    {
        TxBad++;
        Log("rtl8153: %d trailing bytes in a %d-byte transfer\n", Length - Off, Length);
    }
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
        SetLink(1);
        if (FlapAt > 0 && !FlapUs)
            FlapUs = Now + (uint64_t)(FlapAt * 1e6);
    }
    if (FlapUs > 1 && Now >= FlapUs)
    {
        FlapUs = 1;
        Log("rtl8153: cable pulled for 3 s (-flap)\n");
        SetLink(0);
        LinkAtUs = Now + 3000000;
    }
}

static void Stats(void)
{
    Log("rtl8153: config %d | ocp rd %lu wr %lu | phy rd %lu wr %lu | resets %lu | cr %02x "
        "rcr %08x misc1 %04x | rx frames %lu in %lu aggregates, filtered %lu, receiver off "
        "%lu | tx frames %lu in %lu aggregates, bad %lu, while off %lu | link %s\n",
        Config, Reads, Writes, PhyReads, PhyWrites, Resets, Pla[PLA_CR], Get32(Pla + PLA_RCR),
        Get16(Pla + PLA_MISC_1), RxFrames, RxAggregates, RxFiltered, RxOff, TxFrames,
        TxAggregates, TxBad, TxOff, LinkUp ? "up" : "down");
}

static const MODEL Rtl8153 =
{
    "RTL8153",
    DeviceDescriptor,
    GetConfig,
    String,
    Option,
    Init,
    SetConfiguration,
    Control,
    BulkOut,
    BulkIn,
    Tick,
    Stats,
    NULL,
};

int main(int argc, char **argv)
{
    return UsbDevMain(&Rtl8153, argc, argv);
}
