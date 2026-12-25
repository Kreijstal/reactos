/*
 * PROJECT:     ReactOS HP Smart Array (CISS) Storport Miniport
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Common header
 * COPYRIGHT:   Copyright 2026 ReactOS contributors
 */

#pragma once

#include <ntddk.h>
#include <storport.h>
#include <srbhelper.h>

#include "ciss.h"

#define HPSA_TAG                    'aspH'

/* Commands this driver keeps, at most what the controller accepts */
#define HPSA_MAX_COMMANDS           128

/* Kept back from the SRBs: a cache flush and a reset message can always be sent */
#define HPSA_RESERVED_COMMANDS      2

/* Logical volumes are LUNs of bus 0, target 0 */
#define HPSA_MAX_VOLUMES            64

/* With chained SG blocks: entries per command, past the embedded ones */
#define HPSA_MAX_SG_CHAINED         129     /* 512 KiB in pages, plus an unaligned start */
#define HPSA_MAX_SG_PLAIN           31      /* older firmware: never more than 31 */

/* Internal data buffer for REPORT LUNS, READ CAPACITY and friends */
#define HPSA_SCRATCH_SIZE           PAGE_SIZE

/* Timeouts */
#define HPSA_READY_TIMEOUT_MS       120000
#define HPSA_MODE_CHANGE_TIMEOUT_MS 30000
#define HPSA_POLL_COMMAND_MS        30000
#define HPSA_DEFAULT_SRB_TIMEOUT_S  60
#define HPSA_RESET_MESSAGE_TIMEOUT_S 30

/* Timer periods, microseconds */
#define HPSA_TIMER_SLOW_US          1000000     /* timeouts, heartbeat */
#define HPSA_TIMER_POLL_US          10000       /* no interrupts: completion polling */

typedef enum _HPSA_COMMAND_STATE
{
    HpsaCommandFree = 0,
    HpsaCommandActive,
    HpsaCommandDone             /* polled internal command, finished */
} HPSA_COMMAND_STATE;

typedef enum _HPSA_COMMAND_KIND
{
    HpsaKindPolled = 0,         /* internal, waited for by the issuer */
    HpsaKindScsi,               /* an SRB's CDB, passed to a volume */
    HpsaKindFlush,              /* BMIC cache flush on behalf of an SRB */
    HpsaKindReset,              /* reset message from error recovery */
    HpsaKindRescan,             /* REPORT LOGICAL LUNS after a unit attention */
    HpsaKindOrphan              /* SRB given back after a LUN reset, slot still owned by firmware */
} HPSA_COMMAND_KIND;

typedef struct _HPSA_COMMAND
{
    PCISS_COMMAND Block;
    ULONG BlockPhysical;
    PCISS_ERROR_INFO ErrorInfo;
    ULONG ErrorInfoPhysical;
    PCISS_SG_DESCRIPTOR Chain;          /* NULL without chaining */
    ULONG ChainPhysical;

    HPSA_COMMAND_STATE State;
    HPSA_COMMAND_KIND Kind;
    USHORT Sequence;                    /* upper tag half: catches stale completions */
    UCHAR Bucket;                       /* block fetch table index */
    UCHAR Lun;                          /* SRB's LUN, or the reset target */
    BOOLEAN TimedOut;
    PVOID Srb;
    ULONGLONG Deadline;                 /* interrupt time, 100 ns */
    ULONG CompletedTag;                 /* for polled commands */
    LIST_ENTRY Link;                    /* free list, completion list */
} HPSA_COMMAND, *PHPSA_COMMAND;

typedef struct _HPSA_VOLUME
{
    UCHAR Address[8];
    BOOLEAN Present;
    BOOLEAN ResetPending;
    ULONGLONG Blocks;
    ULONG BlockSize;
} HPSA_VOLUME, *PHPSA_VOLUME;

typedef enum _HPSA_ADAPTER_STATE
{
    HpsaAdapterUninitialized = 0,
    HpsaAdapterRunning,
    HpsaAdapterResetting,           /* doorbell reset in progress */
    HpsaAdapterFailed,
    HpsaAdapterStopped
} HPSA_ADAPTER_STATE;

typedef enum _HPSA_RESET_STEP
{
    HpsaResetIdle = 0,
    HpsaResetSettle,
    HpsaResetWaitReady
} HPSA_RESET_STEP;

typedef struct _HPSA_ADAPTER
{
    /* Registers and tables */
    PUCHAR Registers;
    PCISS_CONFIG_TABLE Config;
    PCISS_TRANSPORT_TABLE Transport;
    ULONG BoardId;                      /* subsystem device << 16 | subsystem vendor */
    USHORT DeviceId;
    PCSTR ProductName;

    /* What the controller offers */
    ULONG TransportSupport;
    ULONG MaxCommandsController;
    ULONG MaxSgController;
    ULONG MiscFirmwareSupport;

    /* What is in use */
    BOOLEAN Performant;
    BOOLEAN ChainedSg;
    BOOLEAN DumpMode;
    BOOLEAN MessageInterrupts;
    BOOLEAN HaveInterrupt;
    BOOLEAN Polling;                    /* completions found by the timer, not interrupts */
    BOOLEAN InterruptsMasked;
    BOOLEAN TimerRunning;
    ULONG CommandCount;                 /* HPSA_COMMAND entries in use */
    ULONG MaxSg;                        /* per SRB */
    ULONG BlockFetch[CISS_BLOCK_FETCH_ENTRIES];
    UCHAR BucketForSg[CISS_SG_EMBEDDED + 1];
    HPSA_ADAPTER_STATE State;

    /* Uncached memory */
    PUCHAR Uncached;
    ULONG UncachedPhysical;
    ULONG UncachedSize;
    PULONGLONG ReplyRing;
    ULONG ReplyRingPhysical;
    ULONG ReplyIndex;
    ULONG ReplyCycle;
    PUCHAR Scratch;
    ULONG ScratchPhysical;

    /* Commands */
    HPSA_COMMAND Commands[HPSA_MAX_COMMANDS];
    LIST_ENTRY FreeList;
    ULONG FreeCount;
    ULONG Outstanding;
    KSPIN_LOCK Lock;
    STOR_DPC CompletionDpc;

    /* Volumes */
    HPSA_VOLUME Volumes[HPSA_MAX_VOLUMES];
    ULONG VolumeCount;

    /* Error recovery */
    HPSA_RESET_STEP ResetStep;
    BOOLEAN ControllerResetNeeded;
    BOOLEAN RescanNeeded;
    BOOLEAN RescanActive;
    ULONGLONG ResetDeadline;
    ULONG ControllerResets;
    ULONG LastHeartbeat;
    ULONGLONG HeartbeatChanged;

    /* Statistics, for the log */
    ULONG InterruptCount;
    ULONG LastInterruptCount;
    ULONG PollHits;
    ULONG SlowTicks;
    ULONG PolledCompletions;
    ULONG Timeouts;
} HPSA_ADAPTER, *PHPSA_ADAPTER;

/* hpsactl.c */
BOOLEAN
HpsaFindController(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo);

BOOLEAN
HpsaStartController(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PPORT_CONFIGURATION_INFORMATION ConfigInfo);

BOOLEAN
HpsaEnterTransport(
    _In_ PHPSA_ADAPTER Adapter);

VOID
HpsaSetInterruptMask(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ BOOLEAN Enable);

BOOLEAN
HpsaWaitForReady(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG TimeoutMs);

BOOLEAN
HpsaDiscoverVolumes(
    _In_ PHPSA_ADAPTER Adapter);

BOOLEAN
HpsaFlushCachePolled(
    _In_ PHPSA_ADAPTER Adapter);

/* hpsaio.c */
PHPSA_COMMAND
HpsaAllocateCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ BOOLEAN Reserved);

VOID
HpsaFreeCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command);

VOID
HpsaInitCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ HPSA_COMMAND_KIND Kind,
    _In_reads_(8) const UCHAR *Lun);

VOID
HpsaSubmit(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG TimeoutSeconds);

BOOLEAN
HpsaPollCommand(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PHPSA_COMMAND Command,
    _In_ ULONG TimeoutMs);

BOOLEAN
HpsaStartLunReset(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ UCHAR Lun,
    _In_opt_ PVOID Srb);

ULONG
HpsaDrainCompletions(
    _In_ PHPSA_ADAPTER Adapter);

BOOLEAN
HpsaStartSrb(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PSCSI_REQUEST_BLOCK Srb);

VOID
HpsaCompleteSrb(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PVOID Srb,
    _In_ UCHAR SrbStatus);

VOID
HpsaCheckTimeouts(
    _In_ PHPSA_ADAPTER Adapter);

VOID
HpsaFailOutstanding(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ UCHAR SrbStatus);

ULONGLONG
HpsaNow(VOID);

/* hpsa.c */
BOOLEAN
NTAPI
HpsaMessageInterrupt(
    _In_ PVOID DeviceExtension,
    _In_ ULONG MessageId);

/* Register access */
FORCEINLINE
ULONG
HpsaRead(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG Offset)
{
    return StorPortReadRegisterUlong(Adapter, (PULONG)(Adapter->Registers + Offset));
}

FORCEINLINE
VOID
HpsaWrite(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ ULONG Offset,
    _In_ ULONG Value)
{
    StorPortWriteRegisterUlong(Adapter, (PULONG)(Adapter->Registers + Offset), Value);
}

FORCEINLINE
ULONG
HpsaReadConfig(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PULONG Field)
{
    return StorPortReadRegisterUlong(Adapter, Field);
}

FORCEINLINE
VOID
HpsaWriteConfig(
    _In_ PHPSA_ADAPTER Adapter,
    _In_ PULONG Field,
    _In_ ULONG Value)
{
    StorPortWriteRegisterUlong(Adapter, Field, Value);
}
