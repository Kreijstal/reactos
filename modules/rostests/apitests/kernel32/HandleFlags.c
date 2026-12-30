/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the flags of handles
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <ndk/obfuncs.h>

#define ALL_FLAGS (HANDLE_FLAG_INHERIT | HANDLE_FLAG_PROTECT_FROM_CLOSE)

static
DWORD
GetFlags(HANDLE Handle)
{
    DWORD Flags = 0xdeadbeef;
    BOOL Ret = GetHandleInformation(Handle, &Flags);
    ok(Ret, "GetHandleInformation failed with %lu\n", GetLastError());
    return Flags;
}

static
void
TestHandle(HANDLE Handle)
{
    OBJECT_HANDLE_FLAG_INFORMATION Info;
    OBJECT_BASIC_INFORMATION Basic;
    HANDLE Copy;
    DWORD Flags;
    NTSTATUS Status;
    ACCESS_MASK Access;
    BOOL Ret;

    Flags = GetFlags(Handle);
    ok(Flags == 0, "Got flags %lx\n", Flags);
    Status = NtQueryObject(Handle, ObjectBasicInformation, &Basic, sizeof(Basic), NULL);
    ok(Status == STATUS_SUCCESS, "Got status %lx\n", Status);
    Access = Basic.GrantedAccess;

    for (Flags = 0; Flags <= ALL_FLAGS; Flags++)
    {
        Ret = SetHandleInformation(Handle, ALL_FLAGS, Flags);
        ok(Ret, "SetHandleInformation failed with %lu\n", GetLastError());
        ok(GetFlags(Handle) == Flags, "Got flags %lx, expected %lx\n", GetFlags(Handle), Flags);

        FillMemory(&Info, sizeof(Info), 0xcc);
        Status = NtQueryObject(Handle, ObjectHandleFlagInformation, &Info, sizeof(Info), NULL);
        ok(Status == STATUS_SUCCESS, "Got status %lx\n", Status);
        ok(Info.Inherit == ((Flags & HANDLE_FLAG_INHERIT) != 0), "Got %u for %lx\n", Info.Inherit, Flags);
        ok(Info.ProtectFromClose == ((Flags & HANDLE_FLAG_PROTECT_FROM_CLOSE) != 0),
           "Got %u for %lx\n", Info.ProtectFromClose, Flags);
    }

    /* The handle has both flags now, and the access has not changed */
    Status = NtQueryObject(Handle, ObjectBasicInformation, &Basic, sizeof(Basic), NULL);
    ok(Status == STATUS_SUCCESS, "Got status %lx\n", Status);
    ok(Basic.GrantedAccess == Access, "Got access %lx, expected %lx\n", Basic.GrantedAccess, Access);

    SetLastError(0xdeadbeef);
    Ret = CloseHandle(Handle);
    ok(!Ret, "A protected handle was closed\n");
    ok(GetLastError() == ERROR_INVALID_HANDLE, "Got error %lu\n", GetLastError());

    /* A copy has only the flags that were asked for */
    Ret = DuplicateHandle(GetCurrentProcess(), Handle, GetCurrentProcess(), &Copy, 0, FALSE,
                          DUPLICATE_SAME_ACCESS);
    ok(Ret, "DuplicateHandle failed with %lu\n", GetLastError());
    ok(GetFlags(Copy) == 0, "Got flags %lx\n", GetFlags(Copy));
    ok(CloseHandle(Copy), "The copy cannot be closed\n");

    Ret = DuplicateHandle(GetCurrentProcess(), Handle, GetCurrentProcess(), &Copy, 0, FALSE,
                          DUPLICATE_SAME_ACCESS | DUPLICATE_SAME_ATTRIBUTES);
    ok(Ret, "DuplicateHandle failed with %lu\n", GetLastError());
    ok(GetFlags(Copy) == ALL_FLAGS, "Got flags %lx\n", GetFlags(Copy));
    ok(!CloseHandle(Copy), "The protected copy was closed\n");
    ok(SetHandleInformation(Copy, HANDLE_FLAG_PROTECT_FROM_CLOSE, 0), "Failed with %lu\n", GetLastError());
    ok(GetFlags(Copy) == HANDLE_FLAG_INHERIT, "Got flags %lx\n", GetFlags(Copy));
    ok(CloseHandle(Copy), "The copy cannot be closed\n");

    ok(SetHandleInformation(Handle, ALL_FLAGS, 0), "Failed with %lu\n", GetLastError());
    ok(CloseHandle(Handle), "The handle cannot be closed\n");
}

START_TEST(HandleFlags)
{
    TestHandle(CreateEventW(NULL, FALSE, FALSE, NULL));
    TestHandle(CreateFileW(L"NUL", GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL));
}
