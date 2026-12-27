/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test opening the same closed key from many threads at once
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define MAX_THREADS 8
#define KEYS        64
#define LEVELS      24
#define OPENS       20000

/* The locks of the keys are sorted by a hash of the names, so scatter them */
#define KEY_ID(i) ((ULONG)(i) * 0x9E3779B1)

static HANDLE ParentKey, MiddleKey;
static LONG ThreadCount;
static volatile LONG Arrived;
static volatile LONG Stop;
static LONG WrongStatus;

static NTSTATUS OpenKey(PHANDLE Key, HANDLE Root, PCWSTR Name)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE, Root, NULL);
    return NtOpenKey(Key, KEY_READ, &ObjectAttributes);
}

static NTSTATUS CreateKey(PHANDLE Key, HANDLE Root, PCWSTR Name)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE, Root, NULL);
    return NtCreateKey(Key, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_VOLATILE, NULL);
}

/*
 * All threads open the same missing subkey of a key that nobody has open, at
 * the same time. The kernel takes the key off its list of closed keys for it,
 * and puts it back when the last thread is done. It locks each level of the
 * path, so the more levels are missing, the longer it holds the locks.
 */
static DWORD WINAPI OpenKeysThread(PVOID Parameter)
{
    ULONG Seed = (ULONG)(ULONG_PTR)Parameter;
    volatile ULONG Delay;
    WCHAR Name[64 + LEVELS * 4];
    NTSTATUS Status;
    HANDLE Key;
    ULONG Spins, Level, Length;
    LONG i;

    for (i = 0; i < OPENS; i++)
    {
        _snwprintf(Name, ARRAYSIZE(Name), L"%lx", KEY_ID(i % KEYS));
        Length = wcslen(Name);
        for (Level = 0; Level < LEVELS; Level++)
        {
            Name[Length++] = L'\\';
            Name[Length++] = L'M';
            Name[Length++] = (WCHAR)(L'A' + Level);
        }
        Name[Length] = UNICODE_NULL;

        /* Meet the other threads */
        InterlockedIncrement(&Arrived);
        for (Spins = 0; Arrived < (i + 1) * ThreadCount; Spins++)
        {
            if (Stop)
                return 0;
            if (Spins > 10000)
                Sleep(0);
            else
                YieldProcessor();
        }
        for (Delay = RtlRandom(&Seed) % 32; Delay != 0; Delay--)
            YieldProcessor();

        Status = OpenKey(&Key, MiddleKey, Name);
        if (Status != STATUS_OBJECT_NAME_NOT_FOUND)
            InterlockedIncrement(&WrongStatus);
    }
    return 0;
}

START_TEST(OpenClosedKey)
{
    HANDLE Threads[MAX_THREADS], Key;
    SYSTEM_INFO SystemInfo;
    WCHAR Name[64];
    NTSTATUS Status;
    DWORD Wait;
    LONG i, Progress;

    GetSystemInfo(&SystemInfo);
    ThreadCount = min(max(SystemInfo.dwNumberOfProcessors, 2), MAX_THREADS);

    Status = CreateKey(&ParentKey, NULL, L"\\Registry\\Machine\\SOFTWARE\\RosTestOpenClosedKey");
    if (!NT_SUCCESS(Status))
    {
        skip("Cannot create the key, Status 0x%lx\n", Status);
        return;
    }
    Status = CreateKey(&MiddleKey, ParentKey, L"Middle");
    ok_ntstatus(Status, STATUS_SUCCESS);

    for (i = 0; i < KEYS; i++)
    {
        _snwprintf(Name, ARRAYSIZE(Name), L"%lx", KEY_ID(i));
        Status = CreateKey(&Key, MiddleKey, Name);
        if (!NT_SUCCESS(Status))
            break;
        NtClose(Key);
    }
    ok(i == KEYS, "Creating key %ld failed, Status 0x%lx\n", i, Status);

    /* The kernel gives up its references to closed keys after a few seconds */
    Sleep(7000);

    for (i = 0; i < ThreadCount; i++)
    {
        Threads[i] = CreateThread(NULL, 0, OpenKeysThread, (PVOID)(ULONG_PTR)(i + 1), 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed, error %lu\n", GetLastError());
    }
    /* A busy machine is slow, but only a hang makes no progress at all */
    do
    {
        Progress = Arrived;
        Wait = WaitForMultipleObjects(ThreadCount, Threads, TRUE, 30000);
    } while (Wait == WAIT_TIMEOUT && Arrived != Progress);
    ok(Wait == WAIT_OBJECT_0, "The threads hang after %ld opens, wait returned %lu\n",
       Arrived / ThreadCount, Wait);
    Stop = TRUE;
    ok(WrongStatus == 0, "%ld opens returned a wrong status\n", WrongStatus);
    for (i = 0; i < ThreadCount; i++)
        CloseHandle(Threads[i]);

    /* If the threads hang, the registry does */
    if (Wait != WAIT_OBJECT_0)
        return;

    for (i = 0; i < KEYS; i++)
    {
        _snwprintf(Name, ARRAYSIZE(Name), L"%lx", KEY_ID(i));
        if (NT_SUCCESS(CreateKey(&Key, MiddleKey, Name)))
        {
            NtDeleteKey(Key);
            NtClose(Key);
        }
    }
    NtDeleteKey(MiddleKey);
    NtClose(MiddleKey);
    NtDeleteKey(ParentKey);
    NtClose(ParentKey);
}
