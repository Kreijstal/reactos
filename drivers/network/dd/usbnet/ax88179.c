/*
 * PROJECT:     ReactOS USB Ethernet Driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     ASIX AX88179 / AX88178A USB Gigabit Ethernet
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *              Based on Linux drivers/net/usb/ax88179_178a.c,
 *              Copyright (C) 2011-2013 ASIX
 *
 * A port of Linux's ax88179_178a, function by function: ax88179_reset()
 * at bind, ax88179_status() on the interrupt endpoint, ax88179_link_reset()
 * on the worker when the PHY reports link, ax88179_set_multicast() for the
 * receive filter, ax88179_rx_fixup()/ax88179_tx_fixup() for the framing.
 *
 * One difference: checksum offload stays off (RXCOE/TXCOE written as 0).
 * NDIS here hands down frames whose checksums are already computed and
 * does not consume per-packet receive checksum results, so the engines
 * would only add work.  TSO is not offered either, so the TX header's MSS
 * field is always 0.
 */

#include "usbnet.h"

#define NDEBUG
#include <debug.h>

#define AX88179_PHY_ID                  0x03
#define AX_MCAST_FLTSIZE                8
#define AX_INT_PPLS_LINK                0x00010000
#define AX_RXHDR_CRC_ERR                0x20000000
#define AX_RXHDR_DROP_ERR               0x80000000
#define AX_ACCESS_MAC                   0x01
#define AX_ACCESS_PHY                   0x02
#define AX_ACCESS_EEPROM                0x04
#define AX_ACCESS_EFUS                  0x05
#define AX_PAUSE_WATERLVL_HIGH          0x54
#define AX_PAUSE_WATERLVL_LOW           0x55

#define PHYSICAL_LINK_STATUS            0x02
#define  AX_USB_SS                      0x04
#define  AX_USB_HS                      0x02
#define GENERAL_STATUS                  0x03
#define  AX_SECLD                       0x04
#define AX_SROM_ADDR                    0x07
#define AX_SROM_CMD                     0x0a
#define  EEP_RD                         0x04
#define  EEP_BUSY                       0x10
#define AX_SROM_DATA_LOW                0x08
#define AX_SROM_DATA_HIGH               0x09

#define AX_RX_CTL                       0x0b
#define  AX_RX_CTL_DROPCRCERR           0x0100
#define  AX_RX_CTL_IPE                  0x0200
#define  AX_RX_CTL_START                0x0080
#define  AX_RX_CTL_AP                   0x0020
#define  AX_RX_CTL_AM                   0x0010
#define  AX_RX_CTL_AB                   0x0008
#define  AX_RX_CTL_AMALL                0x0002
#define  AX_RX_CTL_PRO                  0x0001
#define  AX_RX_CTL_STOP                 0x0000

#define AX_NODE_ID                      0x10
#define AX_MULFLTARY                    0x16

#define AX_MEDIUM_STATUS_MODE           0x22
#define  AX_MEDIUM_GIGAMODE             0x01
#define  AX_MEDIUM_FULL_DUPLEX          0x02
#define  AX_MEDIUM_EN_125MHZ            0x08
#define  AX_MEDIUM_RXFLOW_CTRLEN        0x10
#define  AX_MEDIUM_TXFLOW_CTRLEN        0x20
#define  AX_MEDIUM_RECEIVE_EN           0x100
#define  AX_MEDIUM_PS                   0x200

#define AX_MONITOR_MOD                  0x24
#define  AX_MONITOR_MODE_RWMP           0x04
#define  AX_MONITOR_MODE_PMEPOL         0x20
#define  AX_MONITOR_MODE_PMETYPE        0x40

#define AX_GPIO_CTRL                    0x25
#define  AX_GPIO_CTRL_GPIO3EN           0x80
#define  AX_GPIO_CTRL_GPIO2EN           0x40
#define  AX_GPIO_CTRL_GPIO1EN           0x20

#define AX_PHYPWR_RSTCTL                0x26
#define  AX_PHYPWR_RSTCTL_IPRL          0x0020
#define  AX_PHYPWR_RSTCTL_AT            0x1000

#define AX_RX_BULKIN_QCTRL              0x2e
#define AX_CLK_SELECT                   0x33
#define  AX_CLK_SELECT_BCS              0x01
#define  AX_CLK_SELECT_ACS              0x02
#define  AX_CLK_SELECT_ULR              0x08
#define AX_RXCOE_CTL                    0x34
#define AX_TXCOE_CTL                    0x35
#define AX_LEDCTRL                      0x73

#define GMII_PHY_PHYSR                  0x11
#define  GMII_PHY_PHYSR_SMASK           0xc000
#define  GMII_PHY_PHYSR_GIGA            0x8000
#define  GMII_PHY_PHYSR_100             0x4000
#define  GMII_PHY_PHYSR_FULL            0x2000
#define  GMII_PHY_PHYSR_LINK            0x0400

#define GMII_LED_ACT                    0x1a
#define  GMII_LED_ACTIVE_MASK           0xff8f
#define  GMII_LED0_ACTIVE               0x0010
#define  GMII_LED1_ACTIVE               0x0020
#define  GMII_LED2_ACTIVE               0x0040
#define GMII_LED_LINK                   0x1c
#define  GMII_LED_LINK_MASK             0xf888
#define  GMII_LED0_LINK_10              0x0001
#define  GMII_LED0_LINK_100             0x0002
#define  GMII_LED0_LINK_1000            0x0004
#define  GMII_LED1_LINK_10              0x0010
#define  GMII_LED1_LINK_100             0x0020
#define  GMII_LED1_LINK_1000            0x0040
#define  GMII_LED2_LINK_10              0x0100
#define  GMII_LED2_LINK_100             0x0200
#define  GMII_LED2_LINK_1000            0x0400
#define  LED0_ACTIVE                    0x0001
#define  LED0_LINK_10                   0x0002
#define  LED0_LINK_100                  0x0004
#define  LED0_LINK_1000                 0x0008
#define  LED0_FD                        0x0010
#define  LED0_USB3_MASK                 0x001f
#define  LED1_ACTIVE                    0x0020
#define  LED1_LINK_10                   0x0040
#define  LED1_LINK_100                  0x0080
#define  LED1_LINK_1000                 0x0100
#define  LED1_FD                        0x0200
#define  LED1_USB3_MASK                 0x03e0
#define  LED2_ACTIVE                    0x0400
#define  LED2_LINK_10                   0x0800
#define  LED2_LINK_100                  0x1000
#define  LED2_LINK_1000                 0x2000
#define  LED2_FD                        0x4000
#define  LED_VALID                      0x8000
#define  LED2_USB3_MASK                 0x7c00

#define GMII_PHYPAGE                    0x1e
#define GMII_PHY_PAGE_SELECT            0x1f
#define  GMII_PHY_PGSEL_EXT             0x0007
#define  GMII_PHY_PGSEL_PAGE0           0x0000
#define  GMII_PHY_PGSEL_PAGE3           0x0003

/* Standard MII registers */
#define MII_BMCR                        0x00
#define  BMCR_ANENABLE                  0x1000
#define  BMCR_ANRESTART                 0x0200
#define MII_PHYADDR                     0x19
#define MII_MMD_CTRL                    0x0d
#define MII_MMD_DATA                    0x0e
#define  MII_MMD_CTRL_NOINCR            0x4000
#define MDIO_MMD_AN                     7
#define MDIO_AN_EEE_ADV                 60

static const UCHAR Ax88179BulkInSize[4][5] =
{
    { 7, 0x4f, 0,    0x12, 0xff },
    { 7, 0x20, 3,    0x16, 0xff },
    { 7, 0xae, 7,    0x18, 0xff },
    { 7, 0xcc, 0x4c, 0x18, 8    },
};

/* The largest receive aggregate the table above asks for:
 * 1024 * (0x18 + 2), which is the rx_urb_size link_reset sets. */
#define AX88179_RX_URB_SIZE (1024 * (0x18 + 2))

typedef struct _AX88179_PRIVATE
{
    USHORT RxCtl;
} AX88179_PRIVATE, *PAX88179_PRIVATE;

#define AX_PRIV(Adapter) ((PAX88179_PRIVATE)(Adapter)->DriverPrivate)

/* ------------------------------------------------------------------ */
/*  Register access                                                    */
/* ------------------------------------------------------------------ */

static NTSTATUS
AxRead(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value, USHORT Index,
       USHORT Size, PVOID Data)
{
    ULONG Done;
    NTSTATUS Status;

    RtlZeroMemory(Data, Size);
    Status = UsbNetControl(Adapter, USBNET_REQ_VENDOR_IN, Cmd, Value, Index, Data, Size,
                           &Done);
    if (NT_SUCCESS(Status) && Done < Size)
        Status = STATUS_DEVICE_PROTOCOL_ERROR;
    return Status;
}

static NTSTATUS
AxWrite(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value, USHORT Index,
        USHORT Size, const VOID *Data)
{
    return UsbNetControl(Adapter, USBNET_REQ_VENDOR_OUT, Cmd, Value, Index,
                         (PVOID)Data, Size, NULL);
}

static UCHAR
AxRead8(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value)
{
    UCHAR v = 0;
    AxRead(Adapter, Cmd, Value, 1, 1, &v);
    return v;
}

static VOID
AxWrite8(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value, UCHAR v)
{
    AxWrite(Adapter, Cmd, Value, 1, 1, &v);
}

/* ax88179_read_cmd(..., 2, 2, &u16) on a MAC register */
static USHORT
AxRead16(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value, USHORT Index)
{
    UCHAR b[2] = { 0, 0 };
    AxRead(Adapter, Cmd, Value, Index, 2, b);
    return UsbNetGetLe16(b);
}

static VOID
AxWrite16(_In_ PUSBNET_ADAPTER Adapter, UCHAR Cmd, USHORT Value, USHORT Index, USHORT v)
{
    UCHAR b[2];
    UsbNetPutLe16(b, v);
    AxWrite(Adapter, Cmd, Value, Index, 2, b);
}

#define AxMacRead16(A, Reg)        AxRead16((A), AX_ACCESS_MAC, (Reg), 2)
#define AxMacWrite16(A, Reg, V)    AxWrite16((A), AX_ACCESS_MAC, (Reg), 2, (V))
#define AxPhyRead(A, Reg)          AxRead16((A), AX_ACCESS_PHY, AX88179_PHY_ID, (Reg))
#define AxPhyWrite(A, Reg, V)      AxWrite16((A), AX_ACCESS_PHY, AX88179_PHY_ID, (Reg), (V))

/* ------------------------------------------------------------------ */
/*  Chip setup (ax88179_reset and what it calls)                       */
/* ------------------------------------------------------------------ */

/* Wait for the SROM engine; ax88179's 100 ms jiffies loop. */
static BOOLEAN
AxSromWait(_In_ PUSBNET_ADAPTER Adapter)
{
    ULONG i;

    for (i = 0; i < 100; ++i)
    {
        if (!(AxRead8(Adapter, AX_ACCESS_MAC, AX_SROM_CMD) & EEP_BUSY))
            return TRUE;
        UsbNetSleep(1);
    }
    return FALSE;
}

static BOOLEAN
AxCheckEeprom(_In_ PUSBNET_ADAPTER Adapter)
{
    UCHAR Eeprom[20];
    USHORT Csum;
    ULONG i;

    for (i = 0; i < 6; ++i)
    {
        UCHAR Addr = (UCHAR)i, Cmd = EEP_RD;

        if (!NT_SUCCESS(AxWrite(Adapter, AX_ACCESS_MAC, AX_SROM_ADDR, 1, 1, &Addr)))
            return FALSE;
        if (!NT_SUCCESS(AxWrite(Adapter, AX_ACCESS_MAC, AX_SROM_CMD, 1, 1, &Cmd)))
            return FALSE;
        if (!AxSromWait(Adapter))
            return FALSE;
        AxRead(Adapter, AX_ACCESS_MAC, AX_SROM_DATA_LOW, 2, 2, &Eeprom[i * 2]);
        if (i == 0 && Eeprom[0] == 0xff)
            return FALSE;
    }

    Csum = Eeprom[6] + Eeprom[7] + Eeprom[8] + Eeprom[9];
    Csum = (Csum >> 8) + (Csum & 0xff);
    return (Csum + Eeprom[10]) == 0xff;
}

static BOOLEAN
AxCheckEfuse(_In_ PUSBNET_ADAPTER Adapter, _Out_ PUSHORT LedMode)
{
    UCHAR Efuse[64];
    ULONG Csum = 0, i;

    *LedMode = 0;
    if (!NT_SUCCESS(AxRead(Adapter, AX_ACCESS_EFUS, 0, 64, 64, Efuse)))
        return FALSE;
    if (Efuse[0] == 0xff)
        return FALSE;
    for (i = 0; i < 64; ++i)
        Csum += Efuse[i];
    while (Csum > 255)
        Csum = (Csum & 0xff) + ((Csum >> 8) & 0xff);
    if (Csum != 0xff)
        return FALSE;
    *LedMode = (USHORT)((Efuse[51] << 8) | Efuse[52]);
    return TRUE;
}

static USHORT
AxConvertOldLed(_In_ PUSBNET_ADAPTER Adapter)
{
    USHORT Led = AxRead16(Adapter, AX_ACCESS_EEPROM, 0x3c, 1) >> 8;

    switch (Led)
    {
        case 0xfe:
            return LED0_ACTIVE | LED1_LINK_1000 | LED2_LINK_100 | LED_VALID;
        case 0xfd:
            return LED0_ACTIVE | LED1_LINK_1000 | LED2_LINK_100 | LED2_LINK_10 | LED_VALID;
        case 0xfc:
            return LED0_ACTIVE | LED1_ACTIVE | LED1_LINK_1000 | LED2_ACTIVE |
                   LED2_LINK_100 | LED2_LINK_10 | LED_VALID;
        default:
            return LED0_ACTIVE | LED1_LINK_10 | LED1_LINK_100 | LED1_LINK_1000 |
                   LED2_ACTIVE | LED2_LINK_10 | LED2_LINK_100 | LED2_LINK_1000 | LED_VALID;
    }
}

static VOID
AxLedSetting(_In_ PUSBNET_ADAPTER Adapter)
{
    USHORT LedValue, LedAct, LedLink;
    UCHAR Value, LedFd;

    /* UA1 needs its GPIOs enabled. */
    Value = AxRead8(Adapter, AX_ACCESS_MAC, GENERAL_STATUS);
    if (!(Value & AX_SECLD))
        AxWrite8(Adapter, AX_ACCESS_MAC, AX_GPIO_CTRL,
                 AX_GPIO_CTRL_GPIO3EN | AX_GPIO_CTRL_GPIO2EN | AX_GPIO_CTRL_GPIO1EN);

    if (AxCheckEeprom(Adapter))
    {
        AxWrite8(Adapter, AX_ACCESS_MAC, AX_SROM_ADDR, 0x42);
        AxWrite8(Adapter, AX_ACCESS_MAC, AX_SROM_CMD, EEP_RD);
        if (!AxSromWait(Adapter))
            return;
        LedValue = (USHORT)(AxRead8(Adapter, AX_ACCESS_MAC, AX_SROM_DATA_HIGH) << 8);
        LedValue |= AxRead8(Adapter, AX_ACCESS_MAC, AX_SROM_DATA_LOW);
        if (LedValue == 0xffff || !(LedValue & LED_VALID))
            LedValue = AxConvertOldLed(Adapter);
    }
    else if (AxCheckEfuse(Adapter, &LedValue))
    {
        if (LedValue == 0xffff || !(LedValue & LED_VALID))
            LedValue = AxConvertOldLed(Adapter);
    }
    else
    {
        LedValue = AxConvertOldLed(Adapter);
    }

    AxPhyWrite(Adapter, GMII_PHY_PAGE_SELECT, GMII_PHY_PGSEL_EXT);
    AxPhyWrite(Adapter, GMII_PHYPAGE, 0x2c);
    LedAct = AxPhyRead(Adapter, GMII_LED_ACT) & GMII_LED_ACTIVE_MASK;
    LedLink = AxPhyRead(Adapter, GMII_LED_LINK) & GMII_LED_LINK_MASK;

    if (LedValue & LED0_ACTIVE) LedAct |= GMII_LED0_ACTIVE;
    if (LedValue & LED1_ACTIVE) LedAct |= GMII_LED1_ACTIVE;
    if (LedValue & LED2_ACTIVE) LedAct |= GMII_LED2_ACTIVE;
    if (LedValue & LED0_LINK_10) LedLink |= GMII_LED0_LINK_10;
    if (LedValue & LED1_LINK_10) LedLink |= GMII_LED1_LINK_10;
    if (LedValue & LED2_LINK_10) LedLink |= GMII_LED2_LINK_10;
    if (LedValue & LED0_LINK_100) LedLink |= GMII_LED0_LINK_100;
    if (LedValue & LED1_LINK_100) LedLink |= GMII_LED1_LINK_100;
    if (LedValue & LED2_LINK_100) LedLink |= GMII_LED2_LINK_100;
    if (LedValue & LED0_LINK_1000) LedLink |= GMII_LED0_LINK_1000;
    if (LedValue & LED1_LINK_1000) LedLink |= GMII_LED1_LINK_1000;
    if (LedValue & LED2_LINK_1000) LedLink |= GMII_LED2_LINK_1000;

    AxPhyWrite(Adapter, GMII_LED_ACT, LedAct);
    AxPhyWrite(Adapter, GMII_LED_LINK, LedLink);
    AxPhyWrite(Adapter, GMII_PHY_PAGE_SELECT, GMII_PHY_PGSEL_PAGE0);

    LedFd = 0;
    if (LedValue & LED0_FD)
        LedFd |= 0x01;
    else if ((LedValue & LED0_USB3_MASK) == 0)
        LedFd |= 0x02;
    if (LedValue & LED1_FD)
        LedFd |= 0x04;
    else if ((LedValue & LED1_USB3_MASK) == 0)
        LedFd |= 0x08;
    if (LedValue & LED2_FD)
        LedFd |= 0x10;
    else if ((LedValue & LED2_USB3_MASK) == 0)
        LedFd |= 0x20;
    AxWrite8(Adapter, AX_ACCESS_MAC, AX_LEDCTRL, LedFd);
}

/* ax88179_auto_detach(): EEPROM word 0x43 bit 8 enables it. */
static VOID
AxAutoDetach(_In_ PUSBNET_ADAPTER Adapter)
{
    USHORT v;

    if (!NT_SUCCESS(AxRead(Adapter, AX_ACCESS_EEPROM, 0x43, 1, 2, &v)))
        return;
    v = UsbNetGetLe16((PUCHAR)&v);
    if (v == 0xffff || !(v & 0x0100))
        return;

    AxWrite8(Adapter, AX_ACCESS_MAC, AX_CLK_SELECT,
             AxRead8(Adapter, AX_ACCESS_MAC, AX_CLK_SELECT) | AX_CLK_SELECT_ULR);
    AxMacWrite16(Adapter, AX_PHYPWR_RSTCTL,
                 AxMacRead16(Adapter, AX_PHYPWR_RSTCTL) | AX_PHYPWR_RSTCTL_AT);
}

static VOID
AxDisableEee(_In_ PUSBNET_ADAPTER Adapter)
{
    AxPhyWrite(Adapter, GMII_PHY_PAGE_SELECT, GMII_PHY_PGSEL_PAGE3);
    AxPhyWrite(Adapter, MII_PHYADDR, 0x3246);
    AxPhyWrite(Adapter, GMII_PHY_PAGE_SELECT, GMII_PHY_PGSEL_PAGE0);

    /* ax88179_ethtool_set_eee() with nothing advertised */
    AxPhyWrite(Adapter, MII_MMD_CTRL, MDIO_MMD_AN);
    AxPhyWrite(Adapter, MII_MMD_DATA, MDIO_AN_EEE_ADV);
    AxPhyWrite(Adapter, MII_MMD_CTRL, MDIO_MMD_AN | MII_MMD_CTRL_NOINCR);
    AxPhyWrite(Adapter, MII_MMD_DATA, 0);
}

static NDIS_STATUS
AxReset(_In_ PUSBNET_ADAPTER Adapter)
{
    UCHAR Mac[USBNET_ETH_ALEN];
    USHORT Bmcr;
    NTSTATUS Status;

    /* Power up the PHY */
    AxMacWrite16(Adapter, AX_PHYPWR_RSTCTL, 0);
    AxMacWrite16(Adapter, AX_PHYPWR_RSTCTL, AX_PHYPWR_RSTCTL_IPRL);
    UsbNetSleep(500);

    AxWrite8(Adapter, AX_ACCESS_MAC, AX_CLK_SELECT, AX_CLK_SELECT_ACS | AX_CLK_SELECT_BCS);
    UsbNetSleep(200);

    AxAutoDetach(Adapter);

    /* ax88179_get_mac_addr(): the chip's node ID */
    Status = AxRead(Adapter, AX_ACCESS_MAC, AX_NODE_ID, USBNET_ETH_ALEN, USBNET_ETH_ALEN, Mac);
    if (!NT_SUCCESS(Status))
    {
        DPRINT1("usbnet: ax88179: cannot read the node ID: 0x%08lx\n", Status);
        return NDIS_STATUS_ADAPTER_NOT_FOUND;
    }
    RtlCopyMemory(Adapter->PermanentMacAddress, Mac, USBNET_ETH_ALEN);
    AxWrite(Adapter, AX_ACCESS_MAC, AX_NODE_ID, USBNET_ETH_ALEN, USBNET_ETH_ALEN, Mac);

    AxWrite(Adapter, AX_ACCESS_MAC, AX_RX_BULKIN_QCTRL, 5, 5, Ax88179BulkInSize[0]);

    AxWrite8(Adapter, AX_ACCESS_MAC, AX_PAUSE_WATERLVL_LOW, 0x34);
    AxWrite8(Adapter, AX_ACCESS_MAC, AX_PAUSE_WATERLVL_HIGH, 0x52);

    /* Checksum offload off; see the top of the file. */
    AxWrite8(Adapter, AX_ACCESS_MAC, AX_RXCOE_CTL, 0);
    AxWrite8(Adapter, AX_ACCESS_MAC, AX_TXCOE_CTL, 0);

    AxMacWrite16(Adapter, AX_RX_CTL, AX_RX_CTL_DROPCRCERR | AX_RX_CTL_IPE | AX_RX_CTL_START |
                                     AX_RX_CTL_AP | AX_RX_CTL_AMALL | AX_RX_CTL_AB);

    AxWrite8(Adapter, AX_ACCESS_MAC, AX_MONITOR_MOD,
             AX_MONITOR_MODE_PMETYPE | AX_MONITOR_MODE_PMEPOL | AX_MONITOR_MODE_RWMP);

    AxMacWrite16(Adapter, AX_MEDIUM_STATUS_MODE,
                 AX_MEDIUM_RECEIVE_EN | AX_MEDIUM_TXFLOW_CTRLEN | AX_MEDIUM_RXFLOW_CTRLEN |
                 AX_MEDIUM_FULL_DUPLEX | AX_MEDIUM_GIGAMODE);

    AxLedSetting(Adapter);
    AxDisableEee(Adapter);

    /* mii_nway_restart() */
    Bmcr = AxPhyRead(Adapter, MII_BMCR);
    if (Bmcr & BMCR_ANENABLE)
        AxPhyWrite(Adapter, MII_BMCR, Bmcr | BMCR_ANRESTART);

    UsbNetLinkChange(Adapter, FALSE, 0, FALSE);
    return NDIS_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ */
/*  Minidriver callbacks                                               */
/* ------------------------------------------------------------------ */

static NDIS_STATUS
AxBind(_In_ PUSBNET_ADAPTER Adapter)
{
    PAX88179_PRIVATE Priv;

    Priv = ExAllocatePoolWithTag(NonPagedPool, sizeof(*Priv), USBNET_TAG);
    if (Priv == NULL)
        return NDIS_STATUS_RESOURCES;
    RtlZeroMemory(Priv, sizeof(*Priv));
    Adapter->DriverPrivate = Priv;

    Adapter->TxHeadroom = 8;
    Adapter->RxUrbSize = AX88179_RX_URB_SIZE;

    DPRINT1("usbnet: ax88179: link status register 0x%02x, general status 0x%02x\n",
            AxRead8(Adapter, AX_ACCESS_MAC, PHYSICAL_LINK_STATUS),
            AxRead8(Adapter, AX_ACCESS_MAC, GENERAL_STATUS));

    return AxReset(Adapter);
}

static VOID
AxUnbind(_In_ PUSBNET_ADAPTER Adapter)
{
    if (!(Adapter->Flags & USBNET_STATE_REMOVED) && Adapter->DriverPrivate)
    {
        AxMacWrite16(Adapter, AX_RX_CTL, AX_RX_CTL_STOP);
        AxWrite8(Adapter, AX_ACCESS_MAC, AX_CLK_SELECT, 0);
        AxMacWrite16(Adapter, AX_PHYPWR_RSTCTL, 0);
    }
    if (Adapter->DriverPrivate)
        ExFreePoolWithTag(Adapter->DriverPrivate, USBNET_TAG);
    Adapter->DriverPrivate = NULL;
}

/* ax88179_net_reset(), usbnet_open()'s info->reset */
static NDIS_STATUS
AxOpen(_In_ PUSBNET_ADAPTER Adapter)
{
    USHORT v = AxPhyRead(Adapter, GMII_PHY_PHYSR);

    if (v)
    {
        v = AxMacRead16(Adapter, AX_MEDIUM_STATUS_MODE);
        if (!(v & AX_MEDIUM_RECEIVE_EN))
            AxMacWrite16(Adapter, AX_MEDIUM_STATUS_MODE, v | AX_MEDIUM_RECEIVE_EN);
        return NDIS_STATUS_SUCCESS;
    }
    return AxReset(Adapter);
}

static VOID
AxStop(_In_ PUSBNET_ADAPTER Adapter)
{
    AxMacWrite16(Adapter, AX_MEDIUM_STATUS_MODE,
                 AxMacRead16(Adapter, AX_MEDIUM_STATUS_MODE) & ~AX_MEDIUM_RECEIVE_EN);
}

static VOID
AxStatus(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
         _In_ ULONG Length)
{
    BOOLEAN Link;

    if (Length < 8)
        return;

    Link = (UsbNetGetLe32(Data) & AX_INT_PPLS_LINK) != 0;
    if (Link == (Adapter->LinkKnown && Adapter->LinkUp))
        return;

    if (Link)
    {
        /* usbnet_link_change(dev, 1, 1): the carrier comes on once
         * link_reset has programmed the medium. */
        UsbNetDeferEvent(Adapter, USBNET_EVENT_LINK_RESET);
    }
    else
    {
        DPRINT1("usbnet: ax88179: link status is 0\n");
        UsbNetLinkChange(Adapter, FALSE, 0, FALSE);
    }
}

static VOID
AxLinkReset(_In_ PUSBNET_ADAPTER Adapter)
{
    PAX88179_PRIVATE Priv = AX_PRIV(Adapter);
    const UCHAR *BulkIn;
    UCHAR LinkSts, Fifo[4];
    USHORT Mode, Physr;
    ULONG i;
    ULONG64 Speed;

    for (i = 0; i < 100; ++i)
    {
        AxMacWrite16(Adapter, AX_RX_CTL, 0);
        AxMacWrite16(Adapter, AX_RX_CTL, Priv->RxCtl);

        /* Link up: wait until the USB device control TX FIFO drains. */
        AxRead(Adapter, 0x81, 0x8c, 0, 4, Fifo);
        if (!(UsbNetGetLe32(Fifo) & 0x40000000))
            break;
        UsbNetSleep(1);
    }
    if (i == 100)
        return;

    Mode = AX_MEDIUM_RECEIVE_EN | AX_MEDIUM_TXFLOW_CTRLEN | AX_MEDIUM_RXFLOW_CTRLEN;
    LinkSts = AxRead8(Adapter, AX_ACCESS_MAC, PHYSICAL_LINK_STATUS);
    Physr = AxPhyRead(Adapter, GMII_PHY_PHYSR);

    if (!(Physr & GMII_PHY_PHYSR_LINK))
    {
        DPRINT1("usbnet: ax88179: link status is 0\n");
        return;
    }
    else if ((Physr & GMII_PHY_PHYSR_SMASK) == GMII_PHY_PHYSR_GIGA)
    {
        Mode |= AX_MEDIUM_GIGAMODE | AX_MEDIUM_EN_125MHZ;
        BulkIn = (LinkSts & AX_USB_SS) ? Ax88179BulkInSize[0] :
                 (LinkSts & AX_USB_HS) ? Ax88179BulkInSize[1] : Ax88179BulkInSize[3];
        Speed = 1000000000ULL;
    }
    else if ((Physr & GMII_PHY_PHYSR_SMASK) == GMII_PHY_PHYSR_100)
    {
        Mode |= AX_MEDIUM_PS;
        BulkIn = (LinkSts & (AX_USB_SS | AX_USB_HS)) ? Ax88179BulkInSize[2]
                                                     : Ax88179BulkInSize[3];
        Speed = 100000000ULL;
    }
    else
    {
        BulkIn = Ax88179BulkInSize[3];
        Speed = 10000000ULL;
    }

    AxWrite(Adapter, AX_ACCESS_MAC, AX_RX_BULKIN_QCTRL, 5, 5, BulkIn);

    if (Physr & GMII_PHY_PHYSR_FULL)
        Mode |= AX_MEDIUM_FULL_DUPLEX;
    AxMacWrite16(Adapter, AX_MEDIUM_STATUS_MODE, Mode);

    DPRINT1("usbnet: ax88179: link status is 1 (PHYSR 0x%04x, USB link 0x%02x, "
            "medium 0x%04x)\n", Physr, LinkSts, Mode);
    UsbNetLinkChange(Adapter, TRUE, Speed, (Physr & GMII_PHY_PHYSR_FULL) != 0);
}

/* ax88179_set_multicast() */
static VOID
AxSetRxMode(_In_ PUSBNET_ADAPTER Adapter)
{
    PAX88179_PRIVATE Priv = AX_PRIV(Adapter);
    ULONG Filter = Adapter->PacketFilter;
    USHORT RxCtl = AX_RX_CTL_START | AX_RX_CTL_AB | AX_RX_CTL_IPE;

    if (Filter & NDIS_PACKET_TYPE_PROMISCUOUS)
    {
        RxCtl |= AX_RX_CTL_PRO;
    }
    else if (Filter & NDIS_PACKET_TYPE_ALL_MULTICAST)
    {
        RxCtl |= AX_RX_CTL_AMALL;
    }
    else if ((Filter & NDIS_PACKET_TYPE_MULTICAST) && Adapter->MulticastCount)
    {
        UCHAR Hash[AX_MCAST_FLTSIZE];
        UCHAR List[USBNET_MAX_MULTICAST][USBNET_ETH_ALEN];
        ULONG Count, i;
        KIRQL OldIrql;

        KeAcquireSpinLock(&Adapter->FilterLock, &OldIrql);
        Count = Adapter->MulticastCount;
        RtlCopyMemory(List, Adapter->MulticastList, Count * USBNET_ETH_ALEN);
        KeReleaseSpinLock(&Adapter->FilterLock, OldIrql);

        RtlZeroMemory(Hash, sizeof(Hash));
        for (i = 0; i < Count; ++i)
        {
            ULONG Bit = UsbNetEtherCrc(List[i], USBNET_ETH_ALEN) >> 26;
            Hash[Bit >> 3] |= (UCHAR)(1 << (Bit & 7));
        }
        AxWrite(Adapter, AX_ACCESS_MAC, AX_MULFLTARY, AX_MCAST_FLTSIZE, AX_MCAST_FLTSIZE,
                Hash);
        RxCtl |= AX_RX_CTL_AM;
    }

    Priv->RxCtl = RxCtl;
    AxMacWrite16(Adapter, AX_RX_CTL, RxCtl);
}

/* ax88179_rx_fixup() */
static VOID
AxRxFixup(_In_ PUSBNET_ADAPTER Adapter, _In_reads_bytes_(Length) PUCHAR Data,
          _In_ ULONG Length)
{
    ULONG RxHdr, PktCnt, HdrOff, Offset = 0;
    PUCHAR PktHdr;

    if (Length < 4)
        return;
    Length -= 4;
    RxHdr = UsbNetGetLe32(Data + Length);
    PktCnt = RxHdr & 0xffff;
    HdrOff = RxHdr >> 16;

    if (PktCnt == 0)
        return;
    if (PktCnt * 4 + HdrOff > Length)
    {
        UsbNetRxError(Adapter);
        return;
    }
    PktHdr = Data + HdrOff;
    Length = HdrOff;    /* packets must not overlap the metadata */

    for (; PktCnt > 0; PktCnt--, PktHdr += 4)
    {
        ULONG Hdr = UsbNetGetLe32(PktHdr);
        ULONG PktLen = (Hdr >> 16) & 0x1fff;
        ULONG PktLenPadded = (PktLen + 7) & 0xfff8;

        if (PktLen == 0)    /* dummy header used for alignment */
            continue;
        if (Offset + PktLenPadded > Length)
        {
            UsbNetRxError(Adapter);
            return;
        }

        if ((Hdr & (AX_RXHDR_CRC_ERR | AX_RXHDR_DROP_ERR)) || PktLen < 2 + USBNET_ETH_HLEN)
            UsbNetRxError(Adapter);
        else
            /* Two bytes of IP alignment pseudo header first. */
            UsbNetRxFrame(Adapter, Data + Offset + 2, PktLen - 2);

        Offset += PktLenPadded;
    }
}

/* ax88179_tx_fixup() */
static ULONG
AxTxFixup(_In_ PUSBNET_ADAPTER Adapter, _Inout_ PUCHAR Buffer, _In_ ULONG FrameLength)
{
    ULONG Hdr2 = 0;

    if (Adapter->BulkOutMaxPacket && ((FrameLength + 8) % Adapter->BulkOutMaxPacket) == 0)
        Hdr2 |= 0x80008000;     /* enable padding */

    UsbNetPutLe32(Buffer, FrameLength);
    UsbNetPutLe32(Buffer + 4, Hdr2);
    return FrameLength + 8;
}

const USBNET_DRIVER_INFO UsbNetAx88179Info =
{
    "ASIX AX88179 USB 3.0 Gigabit Ethernet",
    0,
    AxBind,
    AxUnbind,
    AxOpen,
    AxStop,
    AxStatus,
    AxLinkReset,
    AxSetRxMode,
    AxRxFixup,
    AxTxFixup,
};

const USBNET_DRIVER_INFO UsbNetAx88178aInfo =
{
    "ASIX AX88178A USB 2.0 Gigabit Ethernet",
    0,
    AxBind,
    AxUnbind,
    AxOpen,
    AxStop,
    AxStatus,
    AxLinkReset,
    AxSetRxMode,
    AxRxFixup,
    AxTxFixup,
};
