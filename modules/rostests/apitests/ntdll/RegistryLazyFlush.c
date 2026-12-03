/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test registry writers racing with the lazy flusher
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

#include <winreg.h>

/*
 * A write to a stable key arms the lazy flush timer. While it runs out,
 * several threads keep setting values on a volatile key: that takes the
 * registry lock exclusively but does not re-arm the timer, so the lazy
 * flusher starts while writers own the lock and queue for it.
 */

#define WRITER_THREADS  4
#define ROUNDS          3
#define ROUND_MS        7000

static HANDLE VolatileKey;
static volatile LONG StopWriters;
static volatile LONG Failures;
static volatile LONG Writes;

static
DWORD
WINAPI
WriterThread(
    _In_ LPVOID Parameter)
{
    UNICODE_STRING ValueName;
    WCHAR Name[16];
    ULONG Data = 0;
    NTSTATUS Status;

    StringCbPrintfW(Name, sizeof(Name), L"W%lu", (ULONG)(ULONG_PTR)Parameter);
    RtlInitUnicodeString(&ValueName, Name);
    while (!StopWriters)
    {
        Data++;
        Status = NtSetValueKey(VolatileKey, &ValueName, 0, REG_DWORD, &Data, sizeof(Data));
        if (!NT_SUCCESS(Status))
            InterlockedIncrement(&Failures);
        InterlockedIncrement(&Writes);
    }
    return 0;
}

START_TEST(RegistryLazyFlush)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"Software\\ntdll-apitest-RegistryLazyFlush");
    UNICODE_STRING VolatileName = RTL_CONSTANT_STRING(L"Volatile");
    UNICODE_STRING ValueName = RTL_CONSTANT_STRING(L"Round");
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE UserKey, StableKey, Threads[WRITER_THREADS];
    NTSTATUS Status;
    ULONG Round, i;

    Status = RtlOpenCurrentUser(KEY_ALL_ACCESS, &UserKey);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
        return;

    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, UserKey, NULL);
    Status = NtCreateKey(&StableKey, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_NON_VOLATILE, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        NtClose(UserKey);
        return;
    }

    InitializeObjectAttributes(&ObjectAttributes, &VolatileName, OBJ_CASE_INSENSITIVE, StableKey, NULL);
    Status = NtCreateKey(&VolatileKey, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_VOLATILE, NULL);
    ok_ntstatus(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        for (Round = 0; Round < ROUNDS; Round++)
        {
            /* Dirty the stable hive: this arms the lazy flush */
            Status = NtSetValueKey(StableKey, &ValueName, 0, REG_DWORD, &Round, sizeof(Round));
            ok_ntstatus(Status, STATUS_SUCCESS);

            StopWriters = FALSE;
            for (i = 0; i < WRITER_THREADS; i++)
            {
                Threads[i] = CreateThread(NULL, 0, WriterThread, (PVOID)(ULONG_PTR)i, 0, NULL);
                ok(Threads[i] != NULL, "CreateThread failed: %lu\n", GetLastError());
            }
            Sleep(ROUND_MS);
            StopWriters = TRUE;
            for (i = 0; i < WRITER_THREADS; i++)
            {
                if (Threads[i])
                {
                    WaitForSingleObject(Threads[i], INFINITE);
                    CloseHandle(Threads[i]);
                }
            }
        }

        ok_long(Failures, 0);
        ok(Writes > 0, "No value was written\n");
        trace("%ld writes\n", Writes);

        NtDeleteKey(VolatileKey);
        NtClose(VolatileKey);
    }

    NtDeleteKey(StableKey);
    NtClose(StableKey);
    NtClose(UserKey);
}
