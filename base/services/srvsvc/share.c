/*
 * PROJECT:     ReactOS Server Service
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Share database
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * Shares live where Windows keeps them: one REG_MULTI_SZ value per share
 * under Services\LanmanServer\Shares ("Path=", "Remark=", "Type=", ...).
 * The administrative shares (IPC$, ADMIN$ and one X$ per fixed drive) are
 * not stored; they are made up on every lookup, as the server does.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <lmcons.h>
#include <lmerr.h>
#include <lmshare.h>

#include "share.h"

#define SHARES_KEY L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Shares"

static DWORD
ShareDbSpecial(PSMBSRV_SHARE *Shares, PDWORD Count)
{
    PSMBSRV_SHARE List;
    DWORD Drives, Index = 0, i;
    WCHAR Root[4] = L"A:\\";

    List = calloc(2 + 26, sizeof(SMBSRV_SHARE));
    if (List == NULL)
        return ERROR_NOT_ENOUGH_MEMORY;

    wcscpy(List[Index].Name, L"ADMIN$");
    GetWindowsDirectoryW(List[Index].Path, MAX_PATH);
    wcscpy(List[Index].Remark, L"Remote Admin");
    List[Index].Type = STYPE_DISKTREE | STYPE_SPECIAL;
    List[Index].MaxUses = (DWORD)-1;
    List[Index].Special = TRUE;
    Index++;

    Drives = GetLogicalDrives();
    for (i = 0; i < 26; i++)
    {
        if (!(Drives & (1 << i)))
            continue;
        Root[0] = (WCHAR)(L'A' + i);
        if (GetDriveTypeW(Root) != DRIVE_FIXED)
            continue;
        List[Index].Name[0] = Root[0];
        List[Index].Name[1] = L'$';
        List[Index].Name[2] = UNICODE_NULL;
        wcscpy(List[Index].Path, Root);
        wcscpy(List[Index].Remark, L"Default share");
        List[Index].Type = STYPE_DISKTREE | STYPE_SPECIAL;
        List[Index].MaxUses = (DWORD)-1;
        List[Index].Special = TRUE;
        Index++;
    }

    wcscpy(List[Index].Name, L"IPC$");
    wcscpy(List[Index].Remark, L"Remote IPC");
    List[Index].Type = STYPE_IPC | STYPE_SPECIAL;
    List[Index].MaxUses = (DWORD)-1;
    List[Index].Special = TRUE;
    Index++;

    *Shares = List;
    *Count = Index;
    return ERROR_SUCCESS;
}

/* Parse one "Key=Value" list (REG_MULTI_SZ) into a share */
static void
ShareDbParse(PCWSTR Name, PCWSTR MultiSz, DWORD Chars, PSMBSRV_SHARE Share)
{
    PCWSTR p = MultiSz, End = MultiSz + Chars;

    memset(Share, 0, sizeof(*Share));
    wcsncpy(Share->Name, Name, SMBSRV_MAX_SHARE_NAME);
    Share->MaxUses = (DWORD)-1;
    while (p < End && *p)
    {
        size_t Len = 0;

        while (p + Len < End && p[Len])
            Len++;

        if (!_wcsnicmp(p, L"Path=", 5))
            wcsncpy(Share->Path, p + 5, MAX_PATH - 1);
        else if (!_wcsnicmp(p, L"Remark=", 7))
            wcsncpy(Share->Remark, p + 7, 255);
        else if (!_wcsnicmp(p, L"Type=", 5))
            Share->Type = wcstoul(p + 5, NULL, 10);
        else if (!_wcsnicmp(p, L"MaxUses=", 8))
            Share->MaxUses = wcstoul(p + 8, NULL, 10);
        p += Len + 1;
    }
}

DWORD
ShareDbEnum(PSMBSRV_SHARE *Shares, PDWORD Count)
{
    PSMBSRV_SHARE Special, List;
    DWORD SpecialCount, Values = 0, MaxName = 0, MaxData = 0, i, Index;
    HKEY Key = NULL;
    PWSTR Name = NULL, Data = NULL;
    DWORD Error;

    Error = ShareDbSpecial(&Special, &SpecialCount);
    if (Error != ERROR_SUCCESS)
        return Error;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, SHARES_KEY, 0, KEY_READ, &Key) == ERROR_SUCCESS)
    {
        RegQueryInfoKeyW(Key, NULL, NULL, NULL, NULL, NULL, NULL,
                         &Values, &MaxName, &MaxData, NULL, NULL);
    }

    List = calloc(SpecialCount + Values + 1, sizeof(SMBSRV_SHARE));
    Name = malloc((MaxName + 1) * sizeof(WCHAR));
    Data = malloc(MaxData + 2 * sizeof(WCHAR));
    if (List == NULL || Name == NULL || Data == NULL)
    {
        free(List);
        free(Name);
        free(Data);
        free(Special);
        if (Key)
            RegCloseKey(Key);
        return ERROR_NOT_ENOUGH_MEMORY;
    }

    /* Windows lists ADMIN$, the drives and IPC$ first */
    memcpy(List, Special, SpecialCount * sizeof(SMBSRV_SHARE));
    free(Special);
    Index = SpecialCount;

    for (i = 0; Key != NULL && i < Values; i++)
    {
        DWORD NameChars = MaxName + 1, DataBytes = MaxData, Type;

        if (RegEnumValueW(Key, i, Name, &NameChars, NULL, &Type, (LPBYTE)Data,
                          &DataBytes) != ERROR_SUCCESS || Type != REG_MULTI_SZ)
        {
            continue;
        }
        memset((PBYTE)Data + DataBytes, 0, 2 * sizeof(WCHAR));
        ShareDbParse(Name, Data, DataBytes / sizeof(WCHAR), &List[Index]);
        Index++;
    }

    if (Key)
        RegCloseKey(Key);
    free(Name);
    free(Data);
    *Shares = List;
    *Count = Index;
    return ERROR_SUCCESS;
}

BOOL
ShareDbLookup(PCWSTR Name, PSMBSRV_SHARE Share)
{
    PSMBSRV_SHARE List;
    DWORD Count, i;
    BOOL Found = FALSE;

    if (ShareDbEnum(&List, &Count) != ERROR_SUCCESS)
        return FALSE;
    for (i = 0; i < Count; i++)
    {
        if (!_wcsicmp(List[i].Name, Name))
        {
            *Share = List[i];
            Found = TRUE;
            break;
        }
    }
    free(List);
    return Found;
}

static int
ShareDbPut(PWSTR Buffer, size_t Chars, PCWSTR Format, ...)
{
    va_list Args;
    int Len;

    va_start(Args, Format);
    Len = _vsnwprintf(Buffer, Chars - 1, Format, Args);
    va_end(Args);
    if (Len < 0)
        Len = (int)Chars - 2;
    Buffer[Len] = UNICODE_NULL;
    return Len + 1;
}

static BOOL
ShareDbValidName(PCWSTR Name)
{
    size_t Len = wcslen(Name);

    if (Len == 0 || Len > NNLEN)
        return FALSE;
    return wcspbrk(Name, L"\\/:*?\"<>|") == NULL;
}

DWORD
ShareDbAdd(const SMBSRV_SHARE *Share)
{
    SMBSRV_SHARE Existing;
    WCHAR Data[MAX_PATH + 256 + 128];
    PWSTR p = Data;
    DWORD Attributes;
    HKEY Key;
    DWORD Error;

    if (!ShareDbValidName(Share->Name))
        return ERROR_INVALID_NAME;
    if (ShareDbLookup(Share->Name, &Existing))
        return NERR_DuplicateShare;

    if ((Share->Type & 0xFF) == STYPE_DISKTREE)
    {
        Attributes = GetFileAttributesW(Share->Path);
        if (Attributes == INVALID_FILE_ATTRIBUTES || !(Attributes & FILE_ATTRIBUTE_DIRECTORY))
            return NERR_UnknownDevDir;
    }
    else
    {
        return ERROR_NOT_SUPPORTED;
    }

    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"CSCFlags=0");
    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"MaxUses=%lu", Share->MaxUses);
    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"Path=%ls", Share->Path);
    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"Permissions=0");
    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"Remark=%ls", Share->Remark);
    p += ShareDbPut(p, Data + ARRAYSIZE(Data) - p, L"Type=%lu", Share->Type & 0xFF);
    *p++ = UNICODE_NULL;

    Error = RegCreateKeyExW(HKEY_LOCAL_MACHINE, SHARES_KEY, 0, NULL, 0, KEY_SET_VALUE,
                            NULL, &Key, NULL);
    if (Error != ERROR_SUCCESS)
        return Error;
    Error = RegSetValueExW(Key, Share->Name, 0, REG_MULTI_SZ, (const BYTE *)Data,
                           (DWORD)((p - Data) * sizeof(WCHAR)));
    RegCloseKey(Key);
    return Error;
}

DWORD
ShareDbDel(PCWSTR Name)
{
    HKEY Key;
    DWORD Error;

    Error = RegOpenKeyExW(HKEY_LOCAL_MACHINE, SHARES_KEY, 0, KEY_SET_VALUE, &Key);
    if (Error != ERROR_SUCCESS)
        return NERR_NetNameNotFound;
    Error = RegDeleteValueW(Key, Name);
    RegCloseKey(Key);
    return (Error == ERROR_FILE_NOT_FOUND) ? NERR_NetNameNotFound : Error;
}

/* Is Name listed in LanmanServer\Parameters\NullSessionShares (REG_MULTI_SZ)? */
BOOL
ShareDbIsNullSessionShare(PCWSTR Name)
{
    WCHAR List[1024];
    DWORD Size = sizeof(List) - 2 * sizeof(WCHAR), Type;
    PCWSTR p;
    HKEY Key;
    BOOL Found = FALSE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\LanmanServer\\Parameters",
                      0, KEY_QUERY_VALUE, &Key) != ERROR_SUCCESS)
    {
        return FALSE;
    }
    ZeroMemory(List, sizeof(List));
    if (RegQueryValueExW(Key, L"NullSessionShares", NULL, &Type, (LPBYTE)List,
                         &Size) == ERROR_SUCCESS && Type == REG_MULTI_SZ)
    {
        for (p = List; *p != UNICODE_NULL; p += wcslen(p) + 1)
        {
            if (!_wcsicmp(p, Name))
            {
                Found = TRUE;
                break;
            }
        }
    }
    RegCloseKey(Key);
    return Found;
}
