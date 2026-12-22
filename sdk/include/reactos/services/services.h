/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS kernel
 * FILE:        include/reactos/services/services.h
 * PURPOSE:     Private interface between SERVICES.EXE and ADVAPI32.DLL
 * PROGRAMMER:  Eric Kohl
 */

#ifndef __SERVICES_SERVICES_H__
#define __SERVICES_SERVICES_H__

/*
 * Internal control codes.
 * Neither in the range of public control codes (1-10 and 11-14 or 16 or 32 or 64)
 * nor in the range of user-defined control codes (128-255).
 */
/* Start a service that shares a process with other services */
#define SERVICE_CONTROL_START_SHARE 80
/* Start a service that runs in its own process */
#define SERVICE_CONTROL_START_OWN   81

/*
 * Start event name used by OpenSCManager
 * to know whether the SCM is initialized.
 */
#define SCM_START_EVENT L"SvcctrlStartEvent_A3752DX"

/*
 * Without the Windows GUI subsystem there is no USER server to send the
 * services process its CTRL_SHUTDOWN_EVENT: Winlogon signals the shutdown
 * event instead, and the SCM signals the shutdown done event once it has
 * sent the services SERVICE_CONTROL_SHUTDOWN.
 */
#define SCM_SHUTDOWN_EVENT      L"SvcctrlShutdownEvent"
#define SCM_SHUTDOWN_DONE_EVENT L"SvcctrlShutdownDoneEvent"

/*
 * The packet has the same layout for 32-bit and 64-bit service processes: the
 * status handle is the SCM's RPC_SERVICE_STATUS_HANDLE index, and the argument
 * vector at dwArgumentsOffset is dwArgumentsCount DWORD offsets, relative to
 * the vector, of the strings that follow it.
 */
typedef struct _SCM_CONTROL_PACKET
{
    DWORD dwSize;
    DWORD dwControl;
    DWORD dwArgumentsCount;
    DWORD dwServiceTag;
    DWORD hServiceStatus;
    DWORD dwServiceNameOffset;
    DWORD dwArgumentsOffset;
} SCM_CONTROL_PACKET, *PSCM_CONTROL_PACKET;

typedef struct _SCM_REPLY_PACKET
{
    DWORD dwError;
} SCM_REPLY_PACKET, *PSCM_REPLY_PACKET;

#endif /* __SERVICES_SERVICES_H__ */

/* EOF */
