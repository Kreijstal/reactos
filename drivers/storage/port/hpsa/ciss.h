/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Command Interface for SCSI-3 Support (CISS) definitions
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 *
 * Written from the Open CISS specification and from what the Linux hpsa
 * driver shows about how Smart Array controllers from the SA5 family on
 * (P410 to P840, Gen6 to Gen9) answer.  The SA5 register block and the
 * layout of the configuration table and command list are fixed by the
 * controller, so the offsets here necessarily match that driver's.
 */

#pragma once

/* SA5 register block at the start of the first memory BAR */
#define CISS_REG_INBOUND_DOORBELL   0x20
#define CISS_REG_INTR_STATUS        0x30
#define CISS_REG_INTR_MASK          0x34
#define CISS_REG_REQUEST_PORT       0x40
#define CISS_REG_REPLY_PORT         0x44
#define CISS_REG_OUTDB_STATUS       0x9C
#define CISS_REG_OUTDB_CLEAR        0xA0
#define CISS_REG_SCRATCHPAD         0xB0
#define CISS_REG_CFGTABLE_BAR       0xB4    /* PCI config offset of the BAR */
#define CISS_REG_CFGTABLE_OFFSET    0xB8    /* offset of the table in it */
#define CISS_REG_SIZE               0x250

/* Inbound doorbell bits */
#define CISS_DB_CHANGE_REQUEST      0x00000001
#define CISS_DB_RESET               0x00000004
#define CISS_DB_RESET2              0x00000020
#define CISS_DB_CLEAR_EVENTS        0x00000040

/* Scratchpad value of a controller whose firmware runs */
#define CISS_FIRMWARE_READY         0xFFFF0000

/* Interrupt status and mask, simple and performant transport */
#define CISS_SIMPLE_INTR_PENDING    0x08
#define CISS_SIMPLE_INTR_OFF        0x08
#define CISS_PERF_INTR_PENDING      0x04
#define CISS_PERF_INTR_OFF          0x05
#define CISS_OUTDB_PERF_BIT         0x01

/* Reply port value when the simple-mode reply FIFO is empty */
#define CISS_FIFO_EMPTY             0xFFFFFFFF

/* Low bits of a completed tag */
#define CISS_TAG_ERROR              0x02
#define CISS_TAG_CYCLE              0x01    /* performant reply ring */
#define CISS_TAG_STATUS_MASK        0x0F

/* Transport methods (TransportSupport, TransportActive, TransportRequest) */
#define CISS_TRANSPORT_SIMPLE       0x00000002
#define CISS_TRANSPORT_PERFORMANT   0x00000004
#define CISS_TRANSPORT_SHORT_TAGS   0x20000000

/* driver_support bits the host may set */
#define CISS_DRIVER_UNIT_ATTENTION  0x00000001

/* misc_fw_support */
#define CISS_FW_DOORBELL_RESET      0x00000002
#define CISS_FW_DOORBELL_RESET2     0x00000010

#include <pshpack1.h>

typedef struct _CISS_CONFIG_TABLE
{
    UCHAR Signature[4];                 /* "CISS" */
    ULONG SpecValence;
    ULONG TransportSupport;
    ULONG TransportActive;
    ULONG TransportRequest;             /* HostWrite */
    ULONG CommandPoolAddressHigh;
    ULONG CoalesceIntDelay;
    ULONG CoalesceIntCount;
    ULONG CommandsOutMax;
    ULONG BusTypes;
    ULONG TransportTableOffset;
    UCHAR ServerName[16];
    ULONG Heartbeat;
    ULONG DriverSupport;
    ULONG MaxScatterGatherElements;
    ULONG MaxLogicalUnits;
    ULONG MaxPhysicalDevices;
    ULONG MaxPhysicalDrivesPerLogicalUnit;
    ULONG MaxPerformantModeCommands;
    ULONG MaxBlockFetch;
    ULONG PowerConservationSupport;
    ULONG PowerConservationEnable;
    ULONG TmfSupportFlags;
    UCHAR TmfTagMask[8];
    UCHAR Reserved[8];
    ULONG MiscFirmwareSupport;          /* 0x78 */
    UCHAR DriverVersion[32];
    ULONG MaxCachedWriteSize;
    UCHAR DriverScratchpad[16];
    ULONG MaxErrorInfoLength;
    ULONG IoAccelMaxEmbeddedSgCount;
    ULONG IoAccelRequestSizeOffset;
    ULONG EventNotify;
    ULONG ClearEventNotify;
} CISS_CONFIG_TABLE, *PCISS_CONFIG_TABLE;

C_ASSERT(FIELD_OFFSET(CISS_CONFIG_TABLE, MiscFirmwareSupport) == 0x78);
C_ASSERT(FIELD_OFFSET(CISS_CONFIG_TABLE, IoAccelRequestSizeOffset) == 0xB8);

#define CISS_BLOCK_FETCH_ENTRIES    8
#define CISS_MAX_REPLY_QUEUES       64

/* Performant mode transport table, at TransportTableOffset from the config table */
typedef struct _CISS_TRANSPORT_TABLE
{
    ULONG BlockFetch[CISS_BLOCK_FETCH_ENTRIES];
    ULONG ReplyQueueSize;
    ULONG ReplyQueueCount;
    ULONG ReplyQueueCounterLow;
    ULONG ReplyQueueCounterHigh;
    struct
    {
        ULONG Low;
        ULONG High;
    } ReplyQueueAddress[CISS_MAX_REPLY_QUEUES];
} CISS_TRANSPORT_TABLE, *PCISS_TRANSPORT_TABLE;

/* Command list */

#define CISS_TYPE_COMMAND           0
#define CISS_TYPE_MESSAGE           1

#define CISS_ATTR_SIMPLE            4
#define CISS_ATTR_HEAD_OF_QUEUE     5

#define CISS_XFER_NONE              0
#define CISS_XFER_WRITE             1
#define CISS_XFER_READ              2

#define CISS_TYPE_ATTR_DIR(Type, Attr, Dir) \
    ((UCHAR)((((Dir) & 3) << 6) | (((Attr) & 7) << 3) | ((Type) & 7)))

typedef struct _CISS_SG_DESCRIPTOR
{
    ULONGLONG Address;
    ULONG Length;
    ULONG Extension;
} CISS_SG_DESCRIPTOR, *PCISS_SG_DESCRIPTOR;

#define CISS_SG_CHAIN               0x80000000
#define CISS_SG_LAST                0x40000000

/* Entries in the command itself; with chaining the last one points to the rest */
#define CISS_SG_EMBEDDED            32

typedef struct _CISS_COMMAND
{
    /* Header */
    UCHAR ReplyQueue;
    UCHAR SgEmbedded;                   /* SG entries in this block */
    USHORT SgTotal;                     /* including chained ones */
    ULONGLONG Tag;
    UCHAR Lun[8];
    /* Request */
    UCHAR CdbLength;
    UCHAR TypeAttrDir;
    USHORT Timeout;
    UCHAR Cdb[16];
    /* Error descriptor */
    ULONGLONG ErrorInfoAddress;
    ULONG ErrorInfoLength;
    CISS_SG_DESCRIPTOR Sg[CISS_SG_EMBEDDED];
} CISS_COMMAND, *PCISS_COMMAND;

C_ASSERT(FIELD_OFFSET(CISS_COMMAND, Cdb) == 24);
C_ASSERT(FIELD_OFFSET(CISS_COMMAND, Sg) == 52);

/* Command blocks are 128-byte aligned: the low bits of their address carry flags */
#define CISS_COMMAND_ALIGNMENT      128
#define CISS_COMMAND_STRIDE \
    ((sizeof(CISS_COMMAND) + CISS_COMMAND_ALIGNMENT - 1) & ~(CISS_COMMAND_ALIGNMENT - 1))

/* Header, request and error descriptor fit in this many 16-byte blocks; each SG entry adds one */
#define CISS_COMMAND_BASE_BLOCKS    4

#define CISS_SENSE_BYTES            32

typedef struct _CISS_ERROR_INFO
{
    UCHAR ScsiStatus;
    UCHAR SenseLength;
    USHORT CommandStatus;
    ULONG ResidualCount;
    UCHAR MoreInfo[8];
    UCHAR SenseInfo[CISS_SENSE_BYTES];
} CISS_ERROR_INFO, *PCISS_ERROR_INFO;

C_ASSERT(sizeof(CISS_ERROR_INFO) == 48);

#include <poppack.h>

/* CommandStatus */
#define CISS_CMD_SUCCESS            0x0000
#define CISS_CMD_TARGET_STATUS      0x0001
#define CISS_CMD_DATA_UNDERRUN      0x0002
#define CISS_CMD_DATA_OVERRUN       0x0003
#define CISS_CMD_INVALID            0x0004
#define CISS_CMD_PROTOCOL_ERROR     0x0005
#define CISS_CMD_HARDWARE_ERROR     0x0006
#define CISS_CMD_CONNECTION_LOST    0x0007
#define CISS_CMD_ABORTED            0x0008
#define CISS_CMD_ABORT_FAILED       0x0009
#define CISS_CMD_UNSOLICITED_ABORT  0x000A
#define CISS_CMD_TIMEOUT            0x000B
#define CISS_CMD_UNABORTABLE        0x000C

/* Messages: CDB[0] of a CISS_TYPE_MESSAGE command */
#define CISS_MSG_ABORT              0x00
#define CISS_MSG_RESET              0x01
#define CISS_MSG_NOOP               0x03

/* CISS_MSG_RESET CDB[1] */
#define CISS_RESET_CONTROLLER       0x00
#define CISS_RESET_BUS              0x01
#define CISS_RESET_TARGET           0x03
#define CISS_RESET_LUN              0x04

/* Controller (LUN address all zero) commands */
#define CISS_REPORT_LOGICAL         0xC2
#define CISS_REPORT_PHYSICAL        0xC3
#define BMIC_READ                   0x26
#define BMIC_WRITE                  0x27
#define BMIC_IDENTIFY_CONTROLLER    0x11
#define BMIC_CACHE_FLUSH            0xC2

/* REPORT LOGICAL LUNS data */
typedef struct _CISS_REPORT_LUNS_HEADER
{
    UCHAR ListLength[4];                /* big endian, bytes of entries */
    UCHAR ExtendedFlag;
    UCHAR Reserved[3];
} CISS_REPORT_LUNS_HEADER, *PCISS_REPORT_LUNS_HEADER;

/* A logical volume's 8-byte address: bits 31:30 of the first dword are 01 */
#define CISS_LUN_IS_LOGICAL(Lun)    (((Lun)[3] & 0xC0) == 0x40)
