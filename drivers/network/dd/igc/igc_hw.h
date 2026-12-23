/*
 * PROJECT:     ReactOS Intel I225/I226 Ethernet Driver
 * LICENSE:     GPL-2.0-only (https://spdx.org/licenses/GPL-2.0-only)
 * PURPOSE:     Hardware layer: registers, descriptors and functions
 * COPYRIGHT:   Copyright (c) 2018 Intel Corporation (Linux igc driver)
 *              Copyright 2026 ReactOS Team
 *
 * This part knows nothing of NDIS. test_igc.c builds it for the host as well.
 */

#pragma once

#define IGC_MAC_LENGTH      6

/* General registers */
#define IGC_CTRL            0x00000
#define IGC_STATUS          0x00008
#define IGC_EECD            0x00010
#define IGC_CTRL_EXT        0x00018
#define IGC_MDIC            0x00020
#define IGC_FCAL            0x00028
#define IGC_FCAH            0x0002C
#define IGC_FCT             0x00030
#define IGC_VET             0x00038
#define IGC_RCTL            0x00100
#define IGC_FCTTV           0x00170
#define IGC_LTRC            0x001A0
#define IGC_TCTL            0x00400
#define IGC_I225_PHPM       0x00E14
#define IGC_EEER            0x00E30
#define IGC_IPCNFG          0x00E38
#define IGC_FCRTL           0x02160
#define IGC_FCRTH           0x02168
#define IGC_RXPBS           0x02404
#define IGC_TXPBS           0x03404
#define IGC_SWSM            0x05B50
#define IGC_SW_FW_SYNC      0x05B5C
#define IGC_LTRMINV         0x05BB0
#define IGC_LTRMAXV         0x05BB4

/* Interrupts */
#define IGC_ICR             0x01500
#define IGC_ICS             0x01504
#define IGC_IMS             0x01508
#define IGC_IMC             0x0150C
#define IGC_IAM             0x01510
#define IGC_GPIE            0x01514
#define IGC_EICS            0x01520
#define IGC_EIMS            0x01524
#define IGC_EIMC            0x01528
#define IGC_EIAC            0x0152C
#define IGC_EIAM            0x01530
#define IGC_EITR(n)         (0x01680 + (n) * 4)
#define IGC_IVAR0           0x01700
#define IGC_IVAR_MISC       0x01740

/* Transmit scheduling */
#define IGC_GTXOFFSET       0x03310
#define IGC_QBVCYCLET       0x0331C
#define IGC_QBVCYCLET_S     0x03320
#define IGC_STQT(n)         (0x03324 + (n) * 4)
#define IGC_ENDQT(n)        (0x03334 + (n) * 4)
#define IGC_TXQCTL(n)       (0x03344 + (n) * 4)
#define IGC_DTXMXPKTSZ      0x0355C
#define IGC_TQAVCTRL        0x03570

/* Statistics, cleared by reading them */
#define IGC_CRCERRS         0x04000
#define IGC_ALGNERRC        0x04004
#define IGC_RXERRC          0x0400C
#define IGC_MPC             0x04010
#define IGC_RLEC            0x04040
#define IGC_RNBC            0x040A0
#define IGC_RUC             0x040A4
#define IGC_ROC             0x040AC

/* Receive filter */
#define IGC_RLPML           0x05004
#define IGC_RFCTL           0x05008
#define IGC_MTA             0x05200
#define IGC_RAL(n)          (0x05400 + (n) * 8)
#define IGC_RAH(n)          (0x05404 + (n) * 8)
#define IGC_MRQC            0x05818
#define IGC_MANC            0x05820
#define IGC_UTA             0x0A000

/* Queues */
#define IGC_RDBAL(n)        (0x0C000 + (n) * 0x40)
#define IGC_RDBAH(n)        (0x0C004 + (n) * 0x40)
#define IGC_RDLEN(n)        (0x0C008 + (n) * 0x40)
#define IGC_SRRCTL(n)       (0x0C00C + (n) * 0x40)
#define IGC_RDH(n)          (0x0C010 + (n) * 0x40)
#define IGC_RDT(n)          (0x0C018 + (n) * 0x40)
#define IGC_RXDCTL(n)       (0x0C028 + (n) * 0x40)
#define IGC_TDBAL(n)        (0x0E000 + (n) * 0x40)
#define IGC_TDBAH(n)        (0x0E004 + (n) * 0x40)
#define IGC_TDLEN(n)        (0x0E008 + (n) * 0x40)
#define IGC_TDH(n)          (0x0E010 + (n) * 0x40)
#define IGC_TDT(n)          (0x0E018 + (n) * 0x40)
#define IGC_TXDCTL(n)       (0x0E028 + (n) * 0x40)

/* The highest register used, plus one */
#define IGC_REGISTER_LENGTH 0x10000

#define IGC_CTRL_GIO_MASTER_DISABLE     0x00000004
#define IGC_CTRL_SLU                    0x00000040
#define IGC_CTRL_FRCSPD                 0x00000800
#define IGC_CTRL_FRCDPX                 0x00001000
#define IGC_CTRL_RST                    0x04000000
#define IGC_CTRL_RFCE                   0x08000000
#define IGC_CTRL_TFCE                   0x10000000
#define IGC_CTRL_PHY_RST                0x80000000

#define IGC_STATUS_FD                   0x00000001
#define IGC_STATUS_LU                   0x00000002
#define IGC_STATUS_TXOFF                0x00000010
#define IGC_STATUS_SPEED_100            0x00000040
#define IGC_STATUS_SPEED_1000           0x00000080
#define IGC_STATUS_GIO_MASTER_ENABLE    0x00080000
#define IGC_STATUS_SPEED_2500           0x00400000

#define IGC_EECD_AUTO_RD                0x00000200
#define IGC_CTRL_EXT_DRV_LOAD           0x10000000
#define IGC_PHY_RST_COMP                0x00000100
#define IGC_MANC_RCV_TCO_EN             0x00020000
#define IGC_MANC_BLK_PHY_RST_ON_IDE     0x00040000

#define IGC_SWSM_SMBI                   0x00000001
#define IGC_SWSM_SWESMBI                0x00000002
#define IGC_SWFW_PHY0_SM                0x00000002

#define IGC_MDIC_REG_SHIFT              16
#define IGC_MDIC_OP_WRITE               0x04000000
#define IGC_MDIC_OP_READ                0x08000000
#define IGC_MDIC_READY                  0x10000000
#define IGC_MDIC_ERROR                  0x40000000

#define IGC_RCTL_EN                     0x00000002
#define IGC_RCTL_SBP                    0x00000004
#define IGC_RCTL_UPE                    0x00000008
#define IGC_RCTL_MPE                    0x00000010
#define IGC_RCTL_LPE                    0x00000020
#define IGC_RCTL_BAM                    0x00008000
#define IGC_RCTL_SECRC                  0x04000000

#define IGC_TCTL_EN                     0x00000002
#define IGC_TCTL_PSP                    0x00000008
#define IGC_TCTL_CT                     0x00000FF0
#define IGC_TCTL_CT_SHIFT               4
#define IGC_TCTL_COLD                   0x003FF000
#define IGC_TCTL_COLD_SHIFT             12
#define IGC_TCTL_RTLC                   0x01000000
#define IGC_COLLISION_THRESHOLD         15
#define IGC_COLLISION_DISTANCE          63

#define IGC_RFCTL_IPV6_EX_DIS           0x00010000
#define IGC_RFCTL_LEF                   0x00040000
#define IGC_RAH_AV                      0x80000000
#define IGC_RAR_ENTRIES                 16
#define IGC_MTA_ENTRIES                 128
#define IGC_UTA_ENTRIES                 128

#define IGC_DCTL_QUEUE_ENABLE           0x02000000
#define IGC_SRRCTL_BSIZEPKT_MASK        0x0000007F
#define IGC_SRRCTL_BSIZEHDR_MASK        0x00003F00
#define IGC_SRRCTL_DESCTYPE_MASK        0x0E000000
#define IGC_SRRCTL_DESCTYPE_ADV_ONEBUF  0x02000000

#define IGC_GPIE_NSICR                  0x00000001
#define IGC_GPIE_MSIX_MODE              0x00000010
#define IGC_GPIE_EIAME                  0x40000000
#define IGC_GPIE_PBA                    0x80000000
#define IGC_IVAR_VALID                  0x80
#define IGC_EITR_20K                    196

#define IGC_ICR_TXDW                    0x00000001
#define IGC_ICR_LSC                     0x00000004
#define IGC_ICR_RXSEQ                   0x00000008
#define IGC_ICR_RXDMT0                  0x00000010
#define IGC_ICR_RXT0                    0x00000080
#define IGC_ICR_DOUTSYNC                0x10000000
#define IGC_ICR_DRSTA                   0x40000000
#define IGC_ICR_INT_ASSERTED            0x80000000

#define IGC_IPCNFG_EEE_AN               0x0000001C
#define IGC_EEER_LPI                    0x00070000
#define IGC_FCRTL_XONE                  0x80000000
#define IGC_RXPBS_SIZE_MASK             0x0000003F
#define IGC_RXPBS_DEFAULT               0x000000A2
#define IGC_TXPBS_DEFAULT               0x04000014
#define IGC_DTXMXPKTSZ_DEFAULT          0x00000098
#define IGC_TQAVCTRL_TSN                0x00000089
#define IGC_LTRV_MASK                   0x000003FF
#define IGC_LTR_SCALE_1024              2
#define IGC_LTR_SCALE_32768             3
#define IGC_LTR_SCALE_SHIFT             10
#define IGC_LTR_LSNP_REQ                0x00008000

/* PHY registers. Those of an MMD have its number in the high word. */
#define IGC_PHY_CONTROL                 0x00
#define IGC_PHY_STATUS                  0x01
#define IGC_PHY_ID1                     0x02
#define IGC_PHY_ID2                     0x03
#define IGC_PHY_AUTONEG_ADV             0x04
#define IGC_PHY_LP_ABILITY              0x05
#define IGC_PHY_1000T_CTRL              0x09
#define IGC_PHY_1000T_STATUS            0x0A
#define IGC_PHY_MMDAC                   0x0D
#define IGC_PHY_MMDAAD                  0x0E
#define IGC_PHY_MULTIGBT_AN_CTRL        0x00070020
#define IGC_MMDAC_FUNC_DATA             0x4000

#define IGC_MII_CR_RESTART_AUTO_NEG     0x0200
#define IGC_MII_CR_POWER_DOWN           0x0800
#define IGC_MII_CR_AUTO_NEG_EN          0x1000
#define IGC_MII_SR_LINK_STATUS          0x0004
#define IGC_MII_SR_AUTONEG_COMPLETE     0x0020
#define IGC_NWAY_10_100                 0x01E0
#define IGC_NWAY_PAUSE                  0x0400
#define IGC_NWAY_ASM_DIR                0x0800
#define IGC_1000T_HD_CAPS               0x0100
#define IGC_1000T_FD_CAPS               0x0200
#define IGC_1000T_REMOTE_RX_STATUS      0x1000
#define IGC_2500T_FD_CAPS               0x0080

/* A descriptor, as the driver writes it */
typedef struct _IGC_DESCRIPTOR
{
    ULONG64 Address;
    ULONG CommandLength;    /* Transmit. Received: status and error */
    ULONG Status;           /* Transmit. Received: length and VLAN tag */
} IGC_DESCRIPTOR, *PIGC_DESCRIPTOR;

#define IGC_TXD_COMMAND                 0x2B300000 /* Data, extended, end, checksum, report */
#define IGC_TXD_PAYLOAD_SHIFT           14
#define IGC_TXD_STATUS_DONE             0x00000001
#define IGC_RXD_STATUS_DONE             0x00000001
#define IGC_RXD_STATUS_END              0x00000002
#define IGC_RXD_ERROR_RXE               0x80000000

/* The largest frame with a VLAN tag, with its checksum */
#define IGC_MAX_FRAME                   1522
#define IGC_BUFFER_SIZE                 2048

typedef struct _IGC_STATISTICS
{
    ULONG64 ReceiveErrors;
    ULONG64 ReceiveMissed;
} IGC_STATISTICS;

typedef struct _IGC_HW
{
    volatile UCHAR *Registers;
    BOOLEAN MsiX;               /* Interrupts come by MSI-X, not by a line or MSI */
    BOOLEAN SemaphoreCleared;
    UCHAR MacAddress[IGC_MAC_LENGTH];
    ULONG PhyId;

    /* Physical addresses and lengths of the two rings, in descriptors */
    ULONG64 TxRing;
    ULONG64 RxRing;
    ULONG TxCount;
    ULONG RxCount;

    /* The link, as IgcHwCheckLink found it */
    BOOLEAN LinkUp;
    BOOLEAN FullDuplex;
    ULONG Speed;                /* Mb/s */

    IGC_STATISTICS Statistics;
} IGC_HW, *PIGC_HW;

/* Provided by the user of this layer. IgcSleep may only be called at PASSIVE_LEVEL. */
VOID IgcStall(ULONG Microseconds);
VOID IgcSleep(ULONG Milliseconds);

static inline ULONG
IgcRead(PIGC_HW Hw, ULONG Register)
{
    return *(volatile ULONG *)(Hw->Registers + Register);
}

static inline VOID
IgcWrite(PIGC_HW Hw, ULONG Register, ULONG Value)
{
    *(volatile ULONG *)(Hw->Registers + Register) = Value;
}

/* These sleep */
BOOLEAN IgcHwInitialize(PIGC_HW Hw);
VOID IgcHwStart(PIGC_HW Hw);
VOID IgcHwStop(PIGC_HW Hw);
VOID IgcHwCheckLink(PIGC_HW Hw);
BOOLEAN IgcReadPhy(PIGC_HW Hw, ULONG Register, PUSHORT Data);
BOOLEAN IgcWritePhy(PIGC_HW Hw, ULONG Register, USHORT Data);

/* These do not */
VOID IgcHwQuiesce(PIGC_HW Hw);
VOID IgcHwSetFilter(PIGC_HW Hw, BOOLEAN Promiscuous, BOOLEAN AllMulticast, BOOLEAN Broadcast,
                    const UCHAR *Addresses, ULONG Count);
VOID IgcHwEnableInterrupts(PIGC_HW Hw);
VOID IgcHwDisableInterrupts(PIGC_HW Hw);
VOID IgcHwUnmaskQueues(PIGC_HW Hw);
VOID IgcHwTriggerInterrupt(PIGC_HW Hw);
VOID IgcHwUpdateStatistics(PIGC_HW Hw);
