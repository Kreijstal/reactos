/*
 * PROJECT:     ReactOS Service Control Manager
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Records with strings as the service control manager sends them
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

/*
 * The manager and its clients can have different pointer sizes, so a record
 * travels with 32-bit offsets from the start of the buffer in place of the
 * pointers. The registry value FailureActions has the same form.
 *
 * The manager counts the sizes of its own, never smaller, records and places
 * the strings behind them. A client can thus widen the records in place.
 */

typedef struct _SCM_WIRE_ENUM_STATUS
{
    DWORD ServiceName;
    DWORD DisplayName;
    SERVICE_STATUS ServiceStatus;
} SCM_WIRE_ENUM_STATUS, *PSCM_WIRE_ENUM_STATUS;

typedef struct _SCM_WIRE_ENUM_STATUS_PROCESS
{
    DWORD ServiceName;
    DWORD DisplayName;
    SERVICE_STATUS_PROCESS ServiceStatusProcess;
} SCM_WIRE_ENUM_STATUS_PROCESS, *PSCM_WIRE_ENUM_STATUS_PROCESS;

typedef struct _SCM_WIRE_CONFIG
{
    DWORD dwServiceType;
    DWORD dwStartType;
    DWORD dwErrorControl;
    DWORD BinaryPathName;
    DWORD LoadOrderGroup;
    DWORD dwTagId;
    DWORD Dependencies;
    DWORD ServiceStartName;
    DWORD DisplayName;
} SCM_WIRE_CONFIG, *PSCM_WIRE_CONFIG;

typedef struct _SCM_WIRE_LOCK_STATUS
{
    DWORD fIsLocked;
    DWORD LockOwner;
    DWORD dwLockDuration;
} SCM_WIRE_LOCK_STATUS, *PSCM_WIRE_LOCK_STATUS;

typedef struct _SCM_WIRE_DESCRIPTION
{
    DWORD Description;
} SCM_WIRE_DESCRIPTION, *PSCM_WIRE_DESCRIPTION;

typedef struct _SCM_WIRE_FAILURE_ACTIONS
{
    DWORD dwResetPeriod;
    DWORD RebootMsg;
    DWORD Command;
    DWORD cActions;
    DWORD Actions;
} SCM_WIRE_FAILURE_ACTIONS, *PSCM_WIRE_FAILURE_ACTIONS;

C_ASSERT(sizeof(SCM_WIRE_ENUM_STATUS) == 36);
C_ASSERT(sizeof(SCM_WIRE_ENUM_STATUS_PROCESS) == 44);
C_ASSERT(sizeof(SCM_WIRE_CONFIG) == 36);
C_ASSERT(sizeof(SCM_WIRE_LOCK_STATUS) == 12);
C_ASSERT(sizeof(SCM_WIRE_FAILURE_ACTIONS) == 20);

/* Manager side: the pointer members hold offsets already */
#define SCM_PACK(Offset) ((DWORD)(ULONG_PTR)(Offset))

static __inline
VOID
ScmPackEnumStatus(PVOID Buffer, DWORD Count)
{
    DWORD i;

    for (i = 0; i < Count; i++)
    {
        ENUM_SERVICE_STATUSW Native = ((LPENUM_SERVICE_STATUSW)Buffer)[i];
        PSCM_WIRE_ENUM_STATUS Wire = (PSCM_WIRE_ENUM_STATUS)Buffer + i;

        Wire->ServiceName = SCM_PACK(Native.lpServiceName);
        Wire->DisplayName = SCM_PACK(Native.lpDisplayName);
        Wire->ServiceStatus = Native.ServiceStatus;
    }
}

static __inline
VOID
ScmPackEnumStatusProcess(PVOID Buffer, DWORD Count)
{
    DWORD i;

    for (i = 0; i < Count; i++)
    {
        ENUM_SERVICE_STATUS_PROCESSW Native = ((LPENUM_SERVICE_STATUS_PROCESSW)Buffer)[i];
        PSCM_WIRE_ENUM_STATUS_PROCESS Wire = (PSCM_WIRE_ENUM_STATUS_PROCESS)Buffer + i;

        Wire->ServiceName = SCM_PACK(Native.lpServiceName);
        Wire->DisplayName = SCM_PACK(Native.lpDisplayName);
        Wire->ServiceStatusProcess = Native.ServiceStatusProcess;
    }
}

static __inline
VOID
ScmPackConfig(PVOID Buffer)
{
    QUERY_SERVICE_CONFIGW Native = *(LPQUERY_SERVICE_CONFIGW)Buffer;
    PSCM_WIRE_CONFIG Wire = (PSCM_WIRE_CONFIG)Buffer;

    Wire->dwServiceType = Native.dwServiceType;
    Wire->dwStartType = Native.dwStartType;
    Wire->dwErrorControl = Native.dwErrorControl;
    Wire->BinaryPathName = SCM_PACK(Native.lpBinaryPathName);
    Wire->LoadOrderGroup = SCM_PACK(Native.lpLoadOrderGroup);
    Wire->dwTagId = Native.dwTagId;
    Wire->Dependencies = SCM_PACK(Native.lpDependencies);
    Wire->ServiceStartName = SCM_PACK(Native.lpServiceStartName);
    Wire->DisplayName = SCM_PACK(Native.lpDisplayName);
}

static __inline
VOID
ScmPackLockStatus(PVOID Buffer)
{
    QUERY_SERVICE_LOCK_STATUSW Native = *(LPQUERY_SERVICE_LOCK_STATUSW)Buffer;
    PSCM_WIRE_LOCK_STATUS Wire = (PSCM_WIRE_LOCK_STATUS)Buffer;

    Wire->fIsLocked = Native.fIsLocked;
    Wire->LockOwner = SCM_PACK(Native.lpLockOwner);
    Wire->dwLockDuration = Native.dwLockDuration;
}

static __inline
VOID
ScmPackDescription(PVOID Buffer)
{
    SERVICE_DESCRIPTIONW Native = *(LPSERVICE_DESCRIPTIONW)Buffer;

    ((PSCM_WIRE_DESCRIPTION)Buffer)->Description = SCM_PACK(Native.lpDescription);
}

static __inline
VOID
ScmPackFailureActions(PVOID Buffer)
{
    SERVICE_FAILURE_ACTIONSW Native = *(LPSERVICE_FAILURE_ACTIONSW)Buffer;
    PSCM_WIRE_FAILURE_ACTIONS Wire = (PSCM_WIRE_FAILURE_ACTIONS)Buffer;

    Wire->dwResetPeriod = Native.dwResetPeriod;
    Wire->RebootMsg = SCM_PACK(Native.lpRebootMsg);
    Wire->Command = SCM_PACK(Native.lpCommand);
    Wire->cActions = Native.cActions;
    Wire->Actions = SCM_PACK(Native.lpsaActions);
}

/* Client side: turn the offsets into pointers, 0 into NULL */
#define SCM_UNPACK(Buffer, Offset) ((Offset) ? (PVOID)((PUCHAR)(Buffer) + (Offset)) : NULL)

static __inline
VOID
ScmUnpackEnumStatus(PVOID Buffer, DWORD Count)
{
    /* The last record first, the native ones reach further */
    while (Count-- > 0)
    {
        SCM_WIRE_ENUM_STATUS Wire = ((PSCM_WIRE_ENUM_STATUS)Buffer)[Count];
        LPENUM_SERVICE_STATUSW Native = (LPENUM_SERVICE_STATUSW)Buffer + Count;

        Native->lpServiceName = (LPWSTR)SCM_UNPACK(Buffer, Wire.ServiceName);
        Native->lpDisplayName = (LPWSTR)SCM_UNPACK(Buffer, Wire.DisplayName);
        Native->ServiceStatus = Wire.ServiceStatus;
    }
}

static __inline
VOID
ScmUnpackEnumStatusProcess(PVOID Buffer, DWORD Count)
{
    while (Count-- > 0)
    {
        SCM_WIRE_ENUM_STATUS_PROCESS Wire = ((PSCM_WIRE_ENUM_STATUS_PROCESS)Buffer)[Count];
        LPENUM_SERVICE_STATUS_PROCESSW Native = (LPENUM_SERVICE_STATUS_PROCESSW)Buffer + Count;

        Native->lpServiceName = (LPWSTR)SCM_UNPACK(Buffer, Wire.ServiceName);
        Native->lpDisplayName = (LPWSTR)SCM_UNPACK(Buffer, Wire.DisplayName);
        Native->ServiceStatusProcess = Wire.ServiceStatusProcess;
    }
}

static __inline
VOID
ScmUnpackConfig(PVOID Buffer)
{
    SCM_WIRE_CONFIG Wire = *(PSCM_WIRE_CONFIG)Buffer;
    LPQUERY_SERVICE_CONFIGW Native = (LPQUERY_SERVICE_CONFIGW)Buffer;

    Native->dwServiceType = Wire.dwServiceType;
    Native->dwStartType = Wire.dwStartType;
    Native->dwErrorControl = Wire.dwErrorControl;
    Native->lpBinaryPathName = (LPWSTR)SCM_UNPACK(Buffer, Wire.BinaryPathName);
    Native->lpLoadOrderGroup = (LPWSTR)SCM_UNPACK(Buffer, Wire.LoadOrderGroup);
    Native->dwTagId = Wire.dwTagId;
    Native->lpDependencies = (LPWSTR)SCM_UNPACK(Buffer, Wire.Dependencies);
    Native->lpServiceStartName = (LPWSTR)SCM_UNPACK(Buffer, Wire.ServiceStartName);
    Native->lpDisplayName = (LPWSTR)SCM_UNPACK(Buffer, Wire.DisplayName);
}

static __inline
VOID
ScmUnpackLockStatus(PVOID Buffer)
{
    SCM_WIRE_LOCK_STATUS Wire = *(PSCM_WIRE_LOCK_STATUS)Buffer;
    LPQUERY_SERVICE_LOCK_STATUSW Native = (LPQUERY_SERVICE_LOCK_STATUSW)Buffer;

    Native->fIsLocked = Wire.fIsLocked;
    Native->lpLockOwner = (LPWSTR)SCM_UNPACK(Buffer, Wire.LockOwner);
    Native->dwLockDuration = Wire.dwLockDuration;
}

static __inline
VOID
ScmUnpackDescription(PVOID Buffer)
{
    SCM_WIRE_DESCRIPTION Wire = *(PSCM_WIRE_DESCRIPTION)Buffer;

    ((LPSERVICE_DESCRIPTIONW)Buffer)->lpDescription =
        (LPWSTR)SCM_UNPACK(Buffer, Wire.Description);
}

static __inline
VOID
ScmUnpackFailureActions(PVOID Buffer)
{
    SCM_WIRE_FAILURE_ACTIONS Wire = *(PSCM_WIRE_FAILURE_ACTIONS)Buffer;
    LPSERVICE_FAILURE_ACTIONSW Native = (LPSERVICE_FAILURE_ACTIONSW)Buffer;

    Native->dwResetPeriod = Wire.dwResetPeriod;
    Native->lpRebootMsg = (LPWSTR)SCM_UNPACK(Buffer, Wire.RebootMsg);
    Native->lpCommand = (LPWSTR)SCM_UNPACK(Buffer, Wire.Command);
    Native->cActions = Wire.cActions;
    Native->lpsaActions = (LPSC_ACTION)SCM_UNPACK(Buffer, Wire.Actions);
}
