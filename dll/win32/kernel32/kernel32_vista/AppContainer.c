/*
 * PROJECT:     ReactOS Win32 Base API
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NT6.2+ application container helpers
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "k32_vista.h"
#include <ndk/sefuncs.h>
#include <securityappcontainer.h>

#define NDEBUG
#include <debug.h>

/* The directory of the application containers, in the one of the session */
#define APPCONTAINER_OBJECTS    L"AppContainerNamedObjects\\"

/* "-" and the digits of a RID */
#define MAX_RID_CHARS           11

/* The fixed parts and all the RIDs a SID can have */
#define MAX_OBJECT_PATH         (RTL_NUMBER_OF(APPCONTAINER_OBJECTS) + 32 + \
                                 SID_MAX_SUB_AUTHORITIES * MAX_RID_CHARS)

static
NTSTATUS
BasepOpenEffectiveToken(
    _Out_ PHANDLE Token)
{
    NTSTATUS Status;

    Status = NtOpenThreadToken(NtCurrentThread(), TOKEN_QUERY, TRUE, Token);
    if (Status == STATUS_NO_TOKEN)
        Status = NtOpenProcessToken(NtCurrentProcess(), TOKEN_QUERY, Token);
    return Status;
}

static
BOOLEAN
BasepIsAppContainerSid(
    _In_ PSID Sid)
{
    static const SID_IDENTIFIER_AUTHORITY PackageAuthority = {SECURITY_APP_PACKAGE_AUTHORITY};
    UCHAR Count;

    if (!RtlValidSid(Sid) ||
        !RtlEqualMemory(RtlIdentifierAuthoritySid(Sid), &PackageAuthority, sizeof(PackageAuthority)))
    {
        return FALSE;
    }

    Count = *RtlSubAuthorityCountSid(Sid);
    return (Count == SECURITY_APP_PACKAGE_RID_COUNT || Count == SECURITY_CHILD_PACKAGE_RID_COUNT) &&
           *RtlSubAuthoritySid(Sid, 0) == SECURITY_APP_PACKAGE_BASE_RID;
}

/* S-1-15-2-<7 RIDs>, and for a child container a directory with its own 4 RIDs in it */
static
VOID
BasepFormatAppContainerPath(
    _In_ PSID Sid,
    _Out_writes_(MAX_OBJECT_PATH) PWSTR Path)
{
    ULONG i, Count = *RtlSubAuthorityCountSid(Sid);
    SIZE_T Used;

    Used = _snwprintf(Path, MAX_OBJECT_PATH, L"%sS-1-15", APPCONTAINER_OBJECTS);
    for (i = 0; i < Count; i++)
    {
        /* MAX_OBJECT_PATH has room for the longest SID */
        ASSERT(Used < MAX_OBJECT_PATH);
        Used += _snwprintf(Path + Used,
                           MAX_OBJECT_PATH - Used,
                           (i == SECURITY_PARENT_PACKAGE_RID_COUNT) ? L"\\%lu" : L"-%lu",
                           *RtlSubAuthoritySid(Sid, i));
    }
}

/*
 * @implemented
 */
BOOL
WINAPI
DECLSPEC_HOTPATCH
GetAppContainerNamedObjectPath(
    _In_opt_ HANDLE Token,
    _In_opt_ PSID AppContainerSid,
    _In_ ULONG ObjectPathLength,
    _Out_writes_opt_(ObjectPathLength) LPWSTR ObjectPath,
    _Out_ PULONG ReturnLength)
{
    union
    {
        TOKEN_APPCONTAINER_INFORMATION Info;
        UCHAR Buffer[sizeof(TOKEN_APPCONTAINER_INFORMATION) + SECURITY_MAX_SID_SIZE];
    } Container;
    WCHAR Path[MAX_OBJECT_PATH];
    HANDLE OwnToken = NULL;
    NTSTATUS Status;
    ULONG Length;

    if (!ReturnLength || (Token && AppContainerSid) || (ObjectPathLength && !ObjectPath))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!AppContainerSid)
    {
        if (!Token)
        {
            Status = BasepOpenEffectiveToken(&OwnToken);
            if (!NT_SUCCESS(Status))
            {
                BaseSetLastNTError(Status);
                return FALSE;
            }
            Token = OwnToken;
        }

        Status = NtQueryInformationToken(Token,
                                         TokenAppContainerSid,
                                         &Container,
                                         sizeof(Container),
                                         &Length);
        if (OwnToken)
            NtClose(OwnToken);
        if (!NT_SUCCESS(Status))
        {
            BaseSetLastNTError(Status);
            return FALSE;
        }

        AppContainerSid = Container.Info.TokenAppContainer;
        if (!AppContainerSid)
        {
            /* An ordinary program */
            SetLastError(ERROR_NOT_APPCONTAINER);
            return FALSE;
        }
    }

    if (!BasepIsAppContainerSid(AppContainerSid))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    BasepFormatAppContainerPath(AppContainerSid, Path);

    /* In characters, with the terminator */
    Length = (ULONG)wcslen(Path) + 1;
    *ReturnLength = Length;
    if (ObjectPathLength < Length)
    {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    RtlCopyMemory(ObjectPath, Path, Length * sizeof(WCHAR));
    return TRUE;
}
