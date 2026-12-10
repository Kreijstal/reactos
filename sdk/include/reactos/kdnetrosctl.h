/*
 * PROJECT:     ReactOS Kernel Debugger over Network
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     ReactOS-private KdDeviceControl requests understood by
 *              ReactOS KDNET extensibility modules
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

/*
 * kdnet.dll asks an extensibility module for diagnostics through the module's
 * optional KdDeviceControl export.  A module that does not implement a request
 * returns STATUS_NOT_SUPPORTED (or leaves KdDeviceControl NULL), so these codes
 * are harmless to send to any module, including Microsoft's.
 */
#define KDNET_ROS_CTL_BASE              0x524F5300 /* 'ROS\0' */

/*
 * Output: KDNET_ROS_DIAGNOSTICS, named register and counter values describing
 * the adapter (chip, registers, ring positions).  kdnet.dll prints them as
 * name=value pairs in the NIC harvest.  Names are fixed by the module.
 */
#define KDNET_ROS_CTL_QUERY_DIAGNOSTICS (KDNET_ROS_CTL_BASE + 1)

#define KDNET_ROS_DIAG_NAME_LENGTH  16
#define KDNET_ROS_DIAG_MAX_VALUES   48

typedef struct _KDNET_ROS_DIAG_VALUE
{
    CHAR Name[KDNET_ROS_DIAG_NAME_LENGTH];
    ULONG64 Value;
} KDNET_ROS_DIAG_VALUE, *PKDNET_ROS_DIAG_VALUE;

typedef struct _KDNET_ROS_DIAGNOSTICS
{
    ULONG Count;
    KDNET_ROS_DIAG_VALUE Values[KDNET_ROS_DIAG_MAX_VALUES];
} KDNET_ROS_DIAGNOSTICS, *PKDNET_ROS_DIAGNOSTICS;

/*
 * Output: KDNET_ROS_RING_STATE, the receive and transmit ring positions and
 * the adapter's command and interrupt state, for KdNetShareRingStats.
 */
#define KDNET_ROS_CTL_QUERY_RING_STATE  (KDNET_ROS_CTL_BASE + 2)

typedef struct _KDNET_ROS_RING_STATE
{
    ULONG RxConsumer;
    ULONG RxDescCount;
    ULONG RxOwnedByNic;
    ULONG TxProducer;
    ULONG TxDescCount;
    ULONG TxOwnedByNic;
    ULONG NicCommand;
    ULONG NicIntrStatus;
    ULONG NicRxConfig;
    ULONG NicIntrLatch;
    ULONG RxOverflows;
    ULONG RxReenables;
} KDNET_ROS_RING_STATE, *PKDNET_ROS_RING_STATE;
