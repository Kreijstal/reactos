/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for who can change the settings of the ext2 driver
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"
#include <winioctl.h>

/* From drivers/filesystems/ext2/inc/common.h */
#define IOCTL_APP_VOLUME_PROPERTY   CTL_CODE(FILE_DEVICE_UNKNOWN, 2000, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APP_QUERY_PERFSTAT    CTL_CODE(FILE_DEVICE_UNKNOWN, 2001, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_APP_MOUNT_POINT       CTL_CODE(FILE_DEVICE_UNKNOWN, 2002, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define PROPERTY_MAGIC              0x4556504D  /* 'EVPM' */
#define MOUNTPOINT_MAGIC            0x45414D4D  /* 'EAMM' */
#define CMD_QUERY_VERSION           0
#define CMD_SET_PROPERTY            3
#define CMD_ADD_DOS_SYMLINK         1
#define CMD_DEL_DOS_SYMLINK         2

typedef struct
{
    ULONG Magic;
    ULONG Flags;
    ULONG Command;
    UCHAR Data[36];
} PROPERTY;

typedef struct
{
    ULONG Magic;
    ULONG Flags;
    ULONG Command;
    CHAR Version[0x1C];
    CHAR Time[0x20];
    CHAR Date[0x20];
} VERSION_INFO;

typedef struct
{
    ULONG Magic;
    ULONG Flags;
    ULONG Size;
    ULONG Command;
    WCHAR Link[256];
    WCHAR Name[256];
} MOUNT_POINT;

static DWORD Send(HANDLE Device, DWORD Code, PVOID Buffer, DWORD InLength, DWORD OutLength)
{
    DWORD Got;

    return DeviceIoControl(Device, Code, Buffer, InLength, Buffer, OutLength, &Got, NULL) ? ERROR_SUCCESS : GetLastError();
}

static DWORD Mount(HANDLE Device, ULONG Command, WCHAR Letter)
{
    static MOUNT_POINT Point;

    memset(&Point, 0, sizeof(Point));
    Point.Magic = MOUNTPOINT_MAGIC;
    Point.Size = sizeof(Point);
    Point.Command = Command;
    Point.Link[0] = Letter;
    wcscpy(Point.Name, L"\\Device\\Null");
    return Send(Device, IOCTL_APP_MOUNT_POINT, &Point, sizeof(Point), sizeof(Point));
}

static HANDLE TokenWithoutAdmins(VOID)
{
    SID_IDENTIFIER_AUTHORITY Authority = { SECURITY_NT_AUTHORITY };
    SID_AND_ATTRIBUTES Admins = { NULL, 0 };
    HANDLE Token, Filtered = NULL, Impersonation = NULL;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &Token))
        return NULL;
    AllocateAndInitializeSid(&Authority, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS,
                             0, 0, 0, 0, 0, 0, &Admins.Sid);
    if (CreateRestrictedToken(Token, 0, 1, &Admins, 0, NULL, 0, NULL, &Filtered))
    {
        DuplicateTokenEx(Filtered, TOKEN_IMPERSONATE | TOKEN_QUERY, NULL, SecurityImpersonation,
                         TokenImpersonation, &Impersonation);
        CloseHandle(Filtered);
    }
    FreeSid(Admins.Sid);
    CloseHandle(Token);
    return Impersonation;
}

START_TEST(Ext2Control)
{
    PROPERTY Property;
    VERSION_INFO Version;
    WCHAR Letter, Drive[] = L"?:", Target[64];
    HANDLE Device, Token;
    DWORD Error;

    Device = CreateFileW(L"\\\\.\\Ext2Fsd", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (Device == INVALID_HANDLE_VALUE)
    {
        skip("The ext2 driver is not loaded, error %lu\n", GetLastError());
        return;
    }

    /* Too short, or nothing at all */
    Error = Send(Device, IOCTL_APP_VOLUME_PROPERTY, NULL, 0, 0);
    ok(Error == ERROR_INVALID_PARAMETER, "error %lu\n", Error);
    Error = Send(Device, IOCTL_APP_QUERY_PERFSTAT, NULL, 0, 0);
    ok(Error == ERROR_INVALID_PARAMETER, "error %lu\n", Error);
    Error = Send(Device, IOCTL_APP_MOUNT_POINT, NULL, 0, 0);
    ok(Error == ERROR_INVALID_PARAMETER, "error %lu\n", Error);

    /* A letter that is free */
    for (Letter = L'Z'; Letter > L'K'; Letter--)
    {
        Drive[0] = Letter;
        if (!QueryDosDeviceW(Drive, Target, _countof(Target)))
            break;
    }
    Error = Mount(Device, CMD_ADD_DOS_SYMLINK, L'\\');
    ok(Error == ERROR_INVALID_PARAMETER, "error %lu\n", Error);

    /* Without the group of the administrators: questions only */
    Token = TokenWithoutAdmins();
    ok(Token != NULL, "error %lu\n", GetLastError());
    ok(SetThreadToken(NULL, Token), "error %lu\n", GetLastError());

    memset(&Version, 0, sizeof(Version));
    Version.Magic = PROPERTY_MAGIC;
    Version.Flags = 1;
    Version.Command = CMD_QUERY_VERSION;
    Error = Send(Device, IOCTL_APP_VOLUME_PROPERTY, &Version, sizeof(Version), sizeof(Version));
    ok(Error == ERROR_SUCCESS, "error %lu\n", Error);
    ok(Version.Version[0] != 0, "No version\n");

    memset(&Property, 0, sizeof(Property));
    Property.Magic = PROPERTY_MAGIC;
    Property.Flags = 1;
    Property.Command = CMD_SET_PROPERTY;
    Error = Send(Device, IOCTL_APP_VOLUME_PROPERTY, &Property, sizeof(Property), sizeof(Property));
    ok(Error == ERROR_ACCESS_DENIED, "error %lu\n", Error);

    Error = Mount(Device, CMD_ADD_DOS_SYMLINK, Letter);
    ok(Error == ERROR_ACCESS_DENIED, "error %lu\n", Error);
    Error = Mount(Device, CMD_DEL_DOS_SYMLINK, L'C');
    ok(Error == ERROR_ACCESS_DENIED, "error %lu\n", Error);
    RevertToSelf();
    CloseHandle(Token);
    ok(!QueryDosDeviceW(Drive, Target, _countof(Target)), "%S exists\n", Drive);

    /* An administrator */
    Error = Mount(Device, CMD_ADD_DOS_SYMLINK, Letter);
    ok(Error == ERROR_SUCCESS, "error %lu\n", Error);
    Target[0] = 0;
    ok(QueryDosDeviceW(Drive, Target, _countof(Target)), "%S: error %lu\n", Drive, GetLastError());
    ok(!wcscmp(Target, L"\\Device\\Null"), "%S is '%S'\n", Drive, Target);
    Error = Mount(Device, CMD_DEL_DOS_SYMLINK, Letter);
    ok(Error == ERROR_SUCCESS, "error %lu\n", Error);
    ok(!QueryDosDeviceW(Drive, Target, _countof(Target)), "%S still exists\n", Drive);

    CloseHandle(Device);
}
