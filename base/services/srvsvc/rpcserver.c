/*
 *  ReactOS Services
 *  Copyright (C) 2015 ReactOS Team
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with this program; if not, write to the Free Software Foundation, Inc.,
 *  51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */
/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS Services
 * FILE:             base/services/srvsvc/rpcserver.c
 * PURPOSE:          Server service
 * PROGRAMMER:       Eric Kohl
 */

/* INCLUDES *****************************************************************/

#include "precomp.h"

#include "ndk/kefuncs.h"
#include "ndk/rtlfuncs.h"
#include "winerror.h"
#include "lmerr.h"
#include <lmcons.h>

/* from <lmshare.h>, which clashes with the generated srvsvc header */
#define STYPE_DISKTREE          0
#define STYPE_SPECIAL           0x80000000
#define SHARE_NETNAME_PARMNUM   1
#define SHARE_PATH_PARMNUM      8
#include <stdlib.h>

WINE_DEFAULT_DEBUG_CHANNEL(srvsvc);

/* FUNCTIONS *****************************************************************/

/* Changing the shares, and seeing their paths, is for administrators */
static
BOOL
SrvCallerIsAdmin(VOID)
{
    SID_IDENTIFIER_AUTHORITY NtAuthority = {SECURITY_NT_AUTHORITY};
    PSID AdminsSid;
    BOOL IsMember = FALSE;

    if (RpcImpersonateClient(NULL) != RPC_S_OK)
        return FALSE;
    if (AllocateAndInitializeSid(&NtAuthority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &AdminsSid))
    {
        if (!CheckTokenMembership(NULL, AdminsSid, &IsMember))
            IsMember = FALSE;
        FreeSid(AdminsSid);
    }
    RpcRevertToSelf();
    return IsMember;
}

DWORD
WINAPI
RpcThreadRoutine(
    LPVOID lpParameter)
{
    RPC_STATUS Status;

    Status = RpcServerUseProtseqEpW(L"ncacn_np", 20, L"\\pipe\\srvsvc", NULL);
    if (Status != RPC_S_OK)
    {
        ERR("RpcServerUseProtseqEpW() failed (Status %lx)\n", Status);
        return 0;
    }

    Status = RpcServerRegisterIf(srvsvc_v3_0_s_ifspec, NULL, NULL);
    if (Status != RPC_S_OK)
    {
        ERR("RpcServerRegisterIf() failed (Status %lx)\n", Status);
        return 0;
    }

    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, FALSE);
    if (Status != RPC_S_OK)
    {
        ERR("RpcServerListen() failed (Status %lx)\n", Status);
    }

    return 0;
}


void __RPC_FAR * __RPC_USER midl_user_allocate(SIZE_T len)
{
    return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, len);
}


void __RPC_USER midl_user_free(void __RPC_FAR * ptr)
{
    HeapFree(GetProcessHeap(), 0, ptr);
}


void __RPC_USER SHARE_DEL_HANDLE_rundown(SHARE_DEL_HANDLE hClientHandle)
{
}


/* Function 0 */
void
__stdcall
Opnum0NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 1 */
void
__stdcall
Opnum1NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 2 */
void
__stdcall
Opnum2NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 3 */
void
__stdcall
Opnum3NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 4 */
void
__stdcall
Opnum4NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}

/* Function 5 */
void
__stdcall
Opnum5NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 6 */
void
__stdcall
Opnum6NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 7 */
void
__stdcall
Opnum7NotUsedOnWire(void)
{
    UNIMPLEMENTED;
}


/* Function 8 */
NET_API_STATUS
__stdcall
NetrConnectionEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *Qualifier,
    LPCONNECT_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return 0;
}


/* Function 9 */
NET_API_STATUS
__stdcall
NetrFileEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *BasePath,
    WCHAR *UserName,
    PFILE_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return 0;
}


/* Function 10 */
NET_API_STATUS
__stdcall
NetrFileGetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD FileId,
    DWORD Level,
    LPFILE_INFO InfoStruct)
{
    UNIMPLEMENTED;
    return 0;
}


/* Function 11 */
NET_API_STATUS
__stdcall
NetrFileClose(
    SRVSVC_HANDLE ServerName,
    DWORD FileId)
{
    UNIMPLEMENTED;
    return 0;
}


/* Function 12 */
NET_API_STATUS
__stdcall
NetrSessionEnum(
    SRVSVC_HANDLE ServerName,
    WCHAR *ClientName,
    WCHAR *UserName,
    PSESSION_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return 0;
}


/* Function 13 */
NET_API_STATUS
__stdcall
NetrSessionDel(
    SRVSVC_HANDLE ServerName,
    WCHAR *ClientName,
    WCHAR *UserName)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 14 */
NET_API_STATUS
__stdcall
NetrShareAdd(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSHARE_INFO InfoStruct,
    DWORD *ParmErr)
{
    SMBSRV_SHARE Share;
    LPSHARE_INFO_2 Info2;

    TRACE("NetrShareAdd(%S %lu %p %p)\n", ServerName, Level, InfoStruct, ParmErr);

    if (Level != 2 && Level != 502 && Level != 503)
        return ERROR_INVALID_LEVEL;
    if (InfoStruct == NULL || InfoStruct->ShareInfo2 == NULL)
    {
        TRACE("no share info (%p)\n", InfoStruct);
        return ERROR_INVALID_PARAMETER;
    }
    TRACE("netname %S type 0x%lx path %S remark %S\n",
          InfoStruct->ShareInfo2->shi2_netname, InfoStruct->ShareInfo2->shi2_type,
          InfoStruct->ShareInfo2->shi2_path, InfoStruct->ShareInfo2->shi2_remark);
    if (!SrvCallerIsAdmin())
        return ERROR_ACCESS_DENIED;

    /* Levels 2, 502 and 503 start with the same members */
    Info2 = InfoStruct->ShareInfo2;
    if (Info2->shi2_netname == NULL || Info2->shi2_netname[0] == UNICODE_NULL)
    {
        if (ParmErr)
            *ParmErr = SHARE_NETNAME_PARMNUM;
        return ERROR_INVALID_PARAMETER;
    }
    if ((Info2->shi2_type & ~STYPE_SPECIAL) == STYPE_DISKTREE &&
        (Info2->shi2_path == NULL || Info2->shi2_path[0] == UNICODE_NULL))
    {
        if (ParmErr)
            *ParmErr = SHARE_PATH_PARMNUM;
        return ERROR_INVALID_PARAMETER;
    }
    if (wcslen(Info2->shi2_netname) > NNLEN ||
        (Info2->shi2_path != NULL && wcslen(Info2->shi2_path) >= MAX_PATH) ||
        (Info2->shi2_remark != NULL && wcslen(Info2->shi2_remark) > MAXCOMMENTSZ))
    {
        return ERROR_INVALID_PARAMETER;
    }

    ZeroMemory(&Share, sizeof(Share));
    wcscpy(Share.Name, Info2->shi2_netname);
    if (Info2->shi2_path != NULL)
        wcscpy(Share.Path, Info2->shi2_path);
    if (Info2->shi2_remark != NULL)
        wcscpy(Share.Remark, Info2->shi2_remark);
    Share.Type = Info2->shi2_type;
    Share.MaxUses = Info2->shi2_max_uses;

    return ShareDbAdd(&Share);
}


static
LPWSTR
SrvDupString(PCWSTR String)
{
    SIZE_T Size = (wcslen(String) + 1) * sizeof(WCHAR);
    LPWSTR Copy = midl_user_allocate(Size);

    if (Copy != NULL)
        CopyMemory(Copy, String, Size);
    return Copy;
}


/* Fill one SHARE_INFO_<Level> entry; the strings are separate allocations,
   as the RPC server stub frees them one by one. */
static
NET_API_STATUS
SrvFillShareInfo(
    DWORD Level,
    const SMBSRV_SHARE *Share,
    PVOID Entry)
{
    switch (Level)
    {
        case 0:
        {
            LPSHARE_INFO_0 Info = Entry;
            Info->shi0_netname = SrvDupString(Share->Name);
            return Info->shi0_netname ? NERR_Success : ERROR_NOT_ENOUGH_MEMORY;
        }

        case 1:
        {
            LPSHARE_INFO_1 Info = Entry;
            Info->shi1_netname = SrvDupString(Share->Name);
            Info->shi1_type = Share->Type;
            Info->shi1_remark = SrvDupString(Share->Remark);
            return (Info->shi1_netname && Info->shi1_remark) ? NERR_Success : ERROR_NOT_ENOUGH_MEMORY;
        }

        case 2:
        case 502:
        {
            /* SHARE_INFO_502_I begins like SHARE_INFO_2 */
            LPSHARE_INFO_2 Info = Entry;
            Info->shi2_netname = SrvDupString(Share->Name);
            Info->shi2_type = Share->Type;
            Info->shi2_remark = SrvDupString(Share->Remark);
            Info->shi2_permissions = 0;
            Info->shi2_max_uses = Share->MaxUses;
            Info->shi2_current_uses = 0;
            Info->shi2_path = SrvDupString(Share->Path);
            Info->shi2_passwd = NULL;
            return (Info->shi2_netname && Info->shi2_remark && Info->shi2_path)
                       ? NERR_Success : ERROR_NOT_ENOUGH_MEMORY;
        }

        case 1005:
        {
            LPSHARE_INFO_1005 Info = Entry;
            Info->shi1005_flags = 0;
            return NERR_Success;
        }
    }
    return ERROR_INVALID_LEVEL;
}


static
SIZE_T
SrvShareInfoSize(DWORD Level)
{
    switch (Level)
    {
        case 0: return sizeof(SHARE_INFO_0);
        case 1: return sizeof(SHARE_INFO_1);
        case 2: return sizeof(SHARE_INFO_2);
        case 502: return sizeof(SHARE_INFO_502_I);
        case 1005: return sizeof(SHARE_INFO_1005);
    }
    return 0;
}


/* Function 15 */
NET_API_STATUS
__stdcall
NetrShareEnum(
    SRVSVC_HANDLE ServerName,
    LPSHARE_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    PSMBSRV_SHARE Shares;
    DWORD Count, Start, i;
    SIZE_T EntrySize;
    PBYTE Buffer;
    NET_API_STATUS Status;

    TRACE("NetrShareEnum(%S %p %lu %p %p)\n",
          ServerName, InfoStruct, PreferedMaximumLength, TotalEntries, ResumeHandle);

    if (InfoStruct == NULL || TotalEntries == NULL)
        return ERROR_INVALID_PARAMETER;

    EntrySize = SrvShareInfoSize(InfoStruct->Level);
    if (EntrySize == 0 || InfoStruct->Level == 1005)
        return ERROR_INVALID_LEVEL;
    if (InfoStruct->ShareInfo.Level0 == NULL)
        return ERROR_INVALID_PARAMETER;

    /* The paths are for administrators */
    if ((InfoStruct->Level == 2 || InfoStruct->Level == 502) && !SrvCallerIsAdmin())
        return ERROR_ACCESS_DENIED;

    Status = ShareDbEnum(&Shares, &Count);
    if (Status != NERR_Success)
        return Status;

    Start = (ResumeHandle != NULL) ? *ResumeHandle : 0;
    if (Start > Count)
        Start = Count;

    Buffer = NULL;
    if (Count > Start)
    {
        Buffer = midl_user_allocate((Count - Start) * EntrySize);
        if (Buffer == NULL)
        {
            free(Shares);
            return ERROR_NOT_ENOUGH_MEMORY;
        }
        for (i = Start; i < Count && Status == NERR_Success; i++)
            Status = SrvFillShareInfo(InfoStruct->Level, &Shares[i],
                                      Buffer + (i - Start) * EntrySize);
    }
    free(Shares);

    /* All containers start with EntriesRead and Buffer */
    InfoStruct->ShareInfo.Level0->EntriesRead = Count - Start;
    InfoStruct->ShareInfo.Level0->Buffer = (LPSHARE_INFO_0)Buffer;
    *TotalEntries = Count;
    if (ResumeHandle != NULL)
        *ResumeHandle = 0;
    return Status;
}


/* Function 16 */
NET_API_STATUS
__stdcall
NetrShareGetInfo(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Level,
    LPSHARE_INFO InfoStruct)
{
    SMBSRV_SHARE Share;
    SIZE_T EntrySize;
    PVOID Entry;
    NET_API_STATUS Status;

    TRACE("NetrShareGetInfo(%S %S %lu %p)\n", ServerName, NetName, Level, InfoStruct);

    if (NetName == NULL || InfoStruct == NULL)
        return ERROR_INVALID_PARAMETER;
    EntrySize = SrvShareInfoSize(Level);
    if (EntrySize == 0)
        return ERROR_INVALID_LEVEL;
    if ((Level == 2 || Level == 502) && !SrvCallerIsAdmin())
        return ERROR_ACCESS_DENIED;
    if (!ShareDbLookup(NetName, &Share))
        return NERR_NetNameNotFound;

    Entry = midl_user_allocate(EntrySize);
    if (Entry == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;
    Status = SrvFillShareInfo(Level, &Share, Entry);
    /* every arm of the union is a pointer */
    InfoStruct->ShareInfo0 = Entry;
    return Status;
}


/* Function 17 */
NET_API_STATUS
__stdcall
NetrShareSetInfo(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Level,
    LPSHARE_INFO ShareInfo,
    DWORD *ParmErr)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 18 */
NET_API_STATUS
__stdcall
NetrShareDel(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Reserved)
{
    SMBSRV_SHARE Share;

    TRACE("NetrShareDel(%S %S %lu)\n", ServerName, NetName, Reserved);

    if (NetName == NULL || NetName[0] == UNICODE_NULL || Reserved != 0)
        return ERROR_INVALID_PARAMETER;
    if (!SrvCallerIsAdmin())
        return ERROR_ACCESS_DENIED;
    if (!ShareDbLookup(NetName, &Share))
        return NERR_NetNameNotFound;
    if (Share.Special)
    {
        /* The administrative shares are not stored; they come back with
           the server, so there is nothing to delete. */
        return NERR_Success;
    }
    return ShareDbDel(Share.Name);
}


/* Function 19 */
NET_API_STATUS
__stdcall
NetrShareDelSticky(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Reserved)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 20 */
NET_API_STATUS
__stdcall
NetrShareCheck(
    SRVSVC_HANDLE ServerName,
    WCHAR *Device,
    DWORD *Type)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 21 */
NET_API_STATUS
__stdcall
NetrServerGetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_INFO *InfoStruct)
{
    WCHAR szComputerName[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD dwComputerNameLength;
    PSERVER_INFO pServerInfo;
    LPWSTR pszName;
    OSVERSIONINFOW VersionInfo;

    TRACE("NetrServerGetInfo(%p %lu %p)\n",
          ServerName, Level, InfoStruct);

    if (Level != 100 && Level != 101 && Level != 102)
    {
        FIXME("level %d unimplemented\n", Level);
        return ERROR_INVALID_LEVEL;
    }

    dwComputerNameLength = MAX_COMPUTERNAME_LENGTH + 1;
    GetComputerNameW(szComputerName, &dwComputerNameLength);
    dwComputerNameLength++; /* include NULL terminator */

    VersionInfo.dwOSVersionInfoSize = sizeof(VersionInfo);
    GetVersionExW(&VersionInfo);

    /* The server stub frees every embedded pointer on its own, so each one
       must be a separate midl_user_allocate block */
    pServerInfo = midl_user_allocate(sizeof(*pServerInfo));
    pszName = midl_user_allocate(dwComputerNameLength * sizeof(WCHAR));
    if (pServerInfo == NULL || pszName == NULL)
    {
        midl_user_free(pServerInfo);
        midl_user_free(pszName);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    wcscpy(pszName, szComputerName);

    switch (Level)
    {
        case 100:
            pServerInfo->ServerInfo100.sv100_platform_id = PLATFORM_ID_NT;
            pServerInfo->ServerInfo100.sv100_name = pszName;
            break;

        case 101:
            pServerInfo->ServerInfo101.sv101_platform_id = PLATFORM_ID_NT;
            pServerInfo->ServerInfo101.sv101_name = pszName;
            pServerInfo->ServerInfo101.sv101_version_major = VersionInfo.dwMajorVersion;
            pServerInfo->ServerInfo101.sv101_version_minor = VersionInfo.dwMinorVersion;
            pServerInfo->ServerInfo101.sv101_type = dwServiceBits | SV_TYPE_NT;
            pServerInfo->ServerInfo101.sv101_comment = NULL; /* FIXME */
            break;

        case 102:
            pServerInfo->ServerInfo102.sv102_platform_id = PLATFORM_ID_NT;
            pServerInfo->ServerInfo102.sv102_name = pszName;
            pServerInfo->ServerInfo102.sv102_version_major = VersionInfo.dwMajorVersion;
            pServerInfo->ServerInfo102.sv102_version_minor = VersionInfo.dwMinorVersion;
            pServerInfo->ServerInfo102.sv102_type = dwServiceBits | SV_TYPE_NT;
            pServerInfo->ServerInfo102.sv102_comment = NULL; /* FIXME */

            pServerInfo->ServerInfo102.sv102_users = 0; /* FIXME */
            pServerInfo->ServerInfo102.sv102_disc = 0; /* FIXME */
            pServerInfo->ServerInfo102.sv102_hidden = SV_VISIBLE; /* FIXME */
            pServerInfo->ServerInfo102.sv102_announce = 0; /* FIXME */
            pServerInfo->ServerInfo102.sv102_anndelta = 0; /* FIXME */
            pServerInfo->ServerInfo102.sv102_licenses = 0; /* FIXME */
            pServerInfo->ServerInfo102.sv102_userpath = NULL; /* FIXME */
            break;
    }

    *InfoStruct = pServerInfo;

    return NERR_Success;
}


/* Function 22 */
NET_API_STATUS
__stdcall
NetrServerSetInfo(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_INFO ServerInfo,
    DWORD *ParmErr)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 23 */
NET_API_STATUS
__stdcall
NetrServerDiskEnum(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    DISK_ENUM_CONTAINER *DiskInfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 24 */
NET_API_STATUS
__stdcall
NetrServerStatisticsGet(
    SRVSVC_HANDLE ServerName,
    WCHAR *Service,
    DWORD Level,
    DWORD Options,
    LPSTAT_SERVER_0 *InfoStruct)
{
    SYSTEM_TIMEOFDAY_INFORMATION TimeOfDayInfo;
    PSTAT_SERVER_0 pStatBuffer = NULL;
    NTSTATUS Status;

    TRACE("NetrServerStatisticsGet(%p %p %lu 0x%lx %p)\n",
          ServerName, Service, Level, Options, InfoStruct);

    if (Level != 0)
        return ERROR_INVALID_LEVEL;

    if (Options != 0)
        return ERROR_INVALID_PARAMETER;

    pStatBuffer = midl_user_allocate(sizeof(STAT_SERVER_0));
    if (pStatBuffer == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    ZeroMemory(pStatBuffer, sizeof(STAT_SERVER_0));

    /* Query the boot time */
    Status = NtQuerySystemInformation(SystemTimeOfDayInformation,
                                      &TimeOfDayInfo,
                                      sizeof(TimeOfDayInfo),
                                      NULL);
    if (NT_SUCCESS(Status))
    {
        ULONG Seconds = 0;
        if (RtlTimeToSecondsSince1970(&TimeOfDayInfo.BootTime, &Seconds))
        {
            pStatBuffer->sts0_start = Seconds;
        }
    }

    // FIXME: Return the actual statistcs data!

    *InfoStruct = pStatBuffer;

    return NERR_Success;
}


/* Function 25 */
NET_API_STATUS
__stdcall
NetrServerTransportAdd(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_TRANSPORT_INFO_0 Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 26 */
NET_API_STATUS
__stdcall
NetrServerTransportEnum(
    SRVSVC_HANDLE ServerName,
    LPSERVER_XPORT_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 27 */
NET_API_STATUS
__stdcall
NetrServerTransportDel(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPSERVER_TRANSPORT_INFO_0 Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 28 */
NET_API_STATUS
__stdcall
NetrRemoteTOD(
    SRVSVC_HANDLE ServerName,
    LPTIME_OF_DAY_INFO *BufferPtr)
{
    SYSTEMTIME SystemTime;
    LARGE_INTEGER Time;
    TIME_ZONE_INFORMATION TimeZoneInfo;
    DWORD TimeZoneId;
    LPTIME_OF_DAY_INFO lpTod;

    TRACE("NetrRemoteTOD(%p %p)\n", ServerName, BufferPtr);

    *BufferPtr = midl_user_allocate(sizeof(TIME_OF_DAY_INFO));
    if (*BufferPtr == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    lpTod = *BufferPtr;

    /* Set the seconds since 1970 */
    NtQuerySystemTime(&Time);
    RtlTimeToSecondsSince1970(&Time,
                              &lpTod->tod_elapsedt);

    /* Set the tick count */
    lpTod->tod_msecs = GetTickCount();

    /* Set the timezone */
    TimeZoneId = GetTimeZoneInformation(&TimeZoneInfo);

    switch (TimeZoneId)
    {
        case TIME_ZONE_ID_UNKNOWN:
            lpTod->tod_timezone = TimeZoneInfo.Bias;
            break;

        case TIME_ZONE_ID_STANDARD:
            lpTod->tod_timezone = TimeZoneInfo.Bias + TimeZoneInfo.StandardBias;
            break;

        case TIME_ZONE_ID_DAYLIGHT:
            lpTod->tod_timezone = TimeZoneInfo.Bias + TimeZoneInfo.DaylightBias;
            break;

        default:
            lpTod->tod_timezone = 0;
    }

    /* Set the ??? */
    lpTod->tod_tinterval = 310;

    /* Set the date and time */
    GetSystemTime(&SystemTime);
    lpTod->tod_hours = SystemTime.wHour;
    lpTod->tod_mins = SystemTime.wMinute;
    lpTod->tod_secs = SystemTime.wSecond;
    lpTod->tod_hunds = SystemTime.wMilliseconds / 10;
    lpTod->tod_day = SystemTime.wDay;
    lpTod->tod_month = SystemTime.wMonth;
    lpTod->tod_year = SystemTime.wYear;
    lpTod->tod_weekday = SystemTime.wDayOfWeek;

    return NERR_Success;
}


/* Function 29 - Not used on wire */
NET_API_STATUS
__stdcall
NetrServerSetServiceBits(
    SRVSVC_HANDLE ServerName,
    WCHAR *Transport,
    DWORD ServiceBits,
    DWORD UpdateImmediately)
{
    FIXME("NetrServerSetServiceBits(%p %s %lx %lu)\n",
          ServerName, debugstr_w(Transport), ServiceBits, UpdateImmediately);

    /* FIXME: Support Transport */
    /* FIXME: Support UpdateImmdiately */

    dwServiceBits = ServiceBits;

    return NERR_Success;
}


/* Function 30 */
NET_API_STATUS
__stdcall
NetprPathType(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName,
    DWORD *PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 31 */
NET_API_STATUS
__stdcall
NetprPathCanonicalize(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName,
    unsigned char *Outbuf,
    DWORD OutbufLen,
    WCHAR *Prefix,
    DWORD *PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 32 */
long
__stdcall
NetprPathCompare(
    SRVSVC_HANDLE ServerName,
    WCHAR *PathName1,
    WCHAR *PathName2,
    DWORD PathType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 33 */
NET_API_STATUS
__stdcall
NetprNameValidate(
    SRVSVC_HANDLE ServerName,
    WCHAR * Name,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 34 */
NET_API_STATUS
__stdcall
NetprNameCanonicalize(
    SRVSVC_HANDLE ServerName,
    WCHAR *Name,
    WCHAR *Outbuf,
    DWORD OutbufLen,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 35 */
long
__stdcall
NetprNameCompare(
    SRVSVC_HANDLE ServerName,
    WCHAR *Name1,
    WCHAR *Name2,
    DWORD NameType,
    DWORD Flags)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 36 */
NET_API_STATUS
__stdcall
NetrShareEnumSticky(
    SRVSVC_HANDLE ServerName,
    LPSHARE_ENUM_STRUCT InfoStruct,
    DWORD PreferedMaximumLength,
    DWORD *TotalEntries,
    DWORD *ResumeHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 37 */
NET_API_STATUS
__stdcall
NetrShareDelStart(
    SRVSVC_HANDLE ServerName,
    WCHAR *NetName,
    DWORD Reserved,
    PSHARE_DEL_HANDLE ContextHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 38 */
NET_API_STATUS
__stdcall
NetrShareDelCommit(
    PSHARE_DEL_HANDLE ContextHandle)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 39 */
DWORD
__stdcall
NetrpGetFileSecurity(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    WCHAR *lpFileName,
    SECURITY_INFORMATION RequestedInformation,
    PADT_SECURITY_DESCRIPTOR *SecurityDescriptor)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 40 */
DWORD
__stdcall
NetrpSetFileSecurity(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    WCHAR *lpFileName,
    SECURITY_INFORMATION SecurityInformation,
    PADT_SECURITY_DESCRIPTOR SecurityDescriptor)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 41 */
NET_API_STATUS
__stdcall
NetrServerTransportAddEx(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPTRANSPORT_INFO Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 42 - Not used on wire */
NET_API_STATUS
__stdcall
NetrServerSetServiceBitsEx(
    SRVSVC_HANDLE ServerName,
    WCHAR *EmulatedServer,
    WCHAR *Transport,
    DWORD ServiceBitsOfInterest,
    DWORD ServiceBits,
    DWORD UpdateImmediately)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 43 */
NET_API_STATUS
__stdcall
NetrDfsGetVersion(
    SRVSVC_HANDLE ServerName,
    DWORD *Version)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 44 */
NET_API_STATUS
__stdcall
NetrDfsCreateLocalPartition(
    SRVSVC_HANDLE ServerName,
    WCHAR *ShareName,
    GUID *EntryUid,
    WCHAR *EntryPrefix,
    WCHAR *ShortName,
    LPNET_DFS_ENTRY_ID_CONTAINER RelationInfo,
    int Force)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 45 */
NET_API_STATUS
__stdcall
NetrDfsDeleteLocalPartition(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 46 */
NET_API_STATUS
__stdcall
NetrDfsSetLocalVolumeState(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long State)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 47 - Not used on wire */
NET_API_STATUS
__stdcall
NetrDfsSetServerInfo(void)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 48 */
NET_API_STATUS
__stdcall
NetrDfsCreateExitPoint(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long Type,
    DWORD ShortPrefixLen,
    WCHAR *ShortPrefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 49 */
NET_API_STATUS
__stdcall
NetrDfsDeleteExitPoint(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix,
    unsigned long Type)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 50 */
NET_API_STATUS
__stdcall
NetrDfsModifyPrefix(
    SRVSVC_HANDLE ServerName,
    GUID *Uid,
    WCHAR *Prefix)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 51 */
NET_API_STATUS
__stdcall
NetrDfsFixLocalVolume(
    SRVSVC_HANDLE ServerName,
    WCHAR *VolumeName,
    unsigned long EntryType,
    unsigned long ServiceType,
    WCHAR *StgId,
    GUID *EntryUid,
    WCHAR *EntryPrefix,
    LPNET_DFS_ENTRY_ID_CONTAINER RelationInfo,
    unsigned long CreateDisposition)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 52 */
NET_API_STATUS
__stdcall
NetrDfsManagerReportSiteInfo(
    SRVSVC_HANDLE ServerName,
    LPDFS_SITELIST_INFO *ppSiteInfo)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}


/* Function 53 */
NET_API_STATUS
__stdcall
NetrServerTransportDelEx(
    SRVSVC_HANDLE ServerName,
    DWORD Level,
    LPTRANSPORT_INFO Buffer)
{
    UNIMPLEMENTED;
    return ERROR_CALL_NOT_IMPLEMENTED;
}

/* EOF */
