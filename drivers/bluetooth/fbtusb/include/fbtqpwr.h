/*
 * PROJECT:     ReactOS FreeBT USB Bluetooth driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Which system and device power queries FreeBT may refuse
 *
 * An armed wait-wake makes the driver refuse a query for a sleep state the
 * device cannot wake the system from.  A query for PowerSystemShutdown is
 * different: no driver may fail it (WDK, IRP_MN_QUERY_POWER), and this one
 * did on every restart and power-off (#885).
 *
 * The values are SYSTEM_POWER_STATE's; no kernel dependency on purpose, so
 * test_qpower.c builds this on the host.
 */

#ifndef _FBTQPWR_H_
#define _FBTQPWR_H_

/* SYSTEM_POWER_STATE PowerSystemShutdown. */
#define FBT_POWER_SYSTEM_SHUTDOWN   6

static __inline int
FreeBT_MustFailSystemQuery(int WaitWakeEnable, int QueryState, int SystemWake)
{
    return WaitWakeEnable &&
           QueryState > SystemWake &&
           QueryState < FBT_POWER_SYSTEM_SHUTDOWN;
}

/* The D-IRP FreeBT requests for an S-IRP is vetoed the same way: a device
 * state deeper than DeviceWake would lose an armed wake-up, which matters for
 * a sleep state, never for shutdown.  ForSystemState is the S-IRP's state, or
 * PowerSystemWorking (1) for a D-IRP of the device's own (idle). */
static __inline int
FreeBT_MustFailDeviceQuery(int WaitWakeEnable, int ForSystemState,
                           int QueryState, int DeviceWake)
{
    return WaitWakeEnable &&
           QueryState > DeviceWake &&
           ForSystemState < FBT_POWER_SYSTEM_SHUTDOWN;
}

#endif /* _FBTQPWR_H_ */
