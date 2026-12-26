/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test opening keys by a path of several levels
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define LEVELS  16
#define OPENS   2000

static HANDLE RootKey;
static UNICODE_STRING IdName = RTL_CONSTANT_STRING(L"Id");

static NTSTATUS OpenKey(PHANDLE Key, HANDLE Root, PCWSTR Name, ULONG Attributes)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE | Attributes, Root, NULL);
    return NtOpenKey(Key, KEY_ALL_ACCESS, &ObjectAttributes);
}

static HANDLE CreateKey(HANDLE Root, PCWSTR Name, ULONG Options, ULONG Id)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;
    NTSTATUS Status;
    HANDLE Key;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE, Root, NULL);
    Status = NtCreateKey(&Key, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_VOLATILE | Options, NULL);
    ok(Status == STATUS_SUCCESS, "Creating %S failed, Status 0x%lx\n", Name, Status);
    if (!NT_SUCCESS(Status))
        return NULL;
    if (Id != 0)
    {
        Status = NtSetValueKey(Key, &IdName, 0, 4 /* REG_DWORD */, &Id, sizeof(Id));
        ok_ntstatus(Status, STATUS_SUCCESS);
    }
    return Key;
}

/* Open the path twice, the second time it may come from the cache */
static void CheckPath_(int Line, PCWSTR Name, ULONG Attributes, ULONG Id, NTSTATUS Expected)
{
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    NTSTATUS Status;
    HANDLE Key;
    ULONG i, Length;

    for (i = 0; i < 2; i++)
    {
        Status = OpenKey(&Key, RootKey, Name, Attributes);
        ok_(__FILE__, Line)(Status == Expected, "%S, open %lu: Status 0x%lx\n", Name, i, Status);
        if (!NT_SUCCESS(Status))
            continue;
        if (Id != 0)
        {
            Status = NtQueryValueKey(Key, &IdName, KeyValuePartialInformation, Info, sizeof(Buffer), &Length);
            ok_(__FILE__, Line)(Status == STATUS_SUCCESS, "%S: query Status 0x%lx\n", Name, Status);
            if (NT_SUCCESS(Status))
                ok_(__FILE__, Line)(*(PULONG)Info->Data == Id, "%S, open %lu: got key %lu, expected %lu\n",
                                    Name, i, *(PULONG)Info->Data, Id);
        }
        NtClose(Key);
    }
}
#define CheckPath(Name, Attributes, Id, Expected) CheckPath_(__LINE__, Name, Attributes, Id, Expected)

static void DeleteKey(PCWSTR Name, ULONG Attributes)
{
    NTSTATUS Status;
    HANDLE Key;

    Status = OpenKey(&Key, RootKey, Name, Attributes);
    ok(Status == STATUS_SUCCESS, "Opening %S failed, Status 0x%lx\n", Name, Status);
    if (NT_SUCCESS(Status))
    {
        Status = NtDeleteKey(Key);
        ok(Status == STATUS_SUCCESS, "Deleting %S failed, Status 0x%lx\n", Name, Status);
        NtClose(Key);
    }
}

/* The shortest time of a few tries, so that other programs do not matter */
static ULONGLONG MeasureOpens(HANDLE Root, PCWSTR Name)
{
    LARGE_INTEGER Start, End;
    ULONGLONG Best = MAXULONGLONG;
    HANDLE Key;
    ULONG i, Try;

    for (Try = 0; Try < 10; Try++)
    {
        QueryPerformanceCounter(&Start);
        for (i = 0; i < OPENS / 10; i++)
        {
            if (NT_SUCCESS(OpenKey(&Key, Root, Name, 0)))
                NtClose(Key);
        }
        QueryPerformanceCounter(&End);
        Best = min(Best, (ULONGLONG)(End.QuadPart - Start.QuadPart));
    }
    return Best;
}

static void Test_Speed(void)
{
    WCHAR Path[LEVELS * 8];
    HANDLE Keys[LEVELS];
    ULONGLONG Direct, Deep;
    ULONG i;

    Path[0] = UNICODE_NULL;
    for (i = 0; i < LEVELS; i++)
    {
        WCHAR Name[8];

        _snwprintf(Name, ARRAYSIZE(Name), L"Lev%lu", i);
        Keys[i] = CreateKey(i ? Keys[i - 1] : RootKey, Name, 0, 0);
        if (i)
            wcscat(Path, L"\\");
        wcscat(Path, Name);
    }

    /* All levels are open, so all of them are in the cache */
    Direct = MeasureOpens(Keys[LEVELS - 2], wcsrchr(Path, L'\\') + 1);
    Deep = MeasureOpens(RootKey, Path);
    trace("One level: %I64u, %u levels: %I64u\n", Direct, LEVELS, Deep);
    ok(Deep < Direct * 4, "Opening %u levels takes %I64u, one level %I64u\n", LEVELS, Deep, Direct);

    for (i = LEVELS; i-- > 0;)
    {
        NtDeleteKey(Keys[i]);
        NtClose(Keys[i]);
    }
}

START_TEST(OpenDeepKey)
{
    static const WCHAR LinkTarget[] = L"\\Registry\\Machine\\SOFTWARE\\RosTestOpenDeepKey\\A";
    UNICODE_STRING LinkValueName = RTL_CONSTANT_STRING(L"SymbolicLinkValue");
    UNICODE_STRING NewName = RTL_CONSTANT_STRING(L"C");
    HANDLE Key, KeyB;
    NTSTATUS Status;

    RootKey = CreateKey(NULL, L"\\Registry\\Machine\\SOFTWARE\\RosTestOpenDeepKey", 0, 0);
    if (!RootKey)
    {
        skip("No key to test with\n");
        return;
    }

    NtClose(CreateKey(RootKey, L"A", 0, 1));
    NtClose(CreateKey(RootKey, L"A\\X", 0, 2));
    NtClose(CreateKey(RootKey, L"A\\X\\K", 0, 3));
    NtClose(CreateKey(RootKey, L"B", 0, 4));
    NtClose(CreateKey(RootKey, L"B\\X", 0, 5));
    NtClose(CreateKey(RootKey, L"B\\X\\K", 0, 6));

    /* Keys with the same names below different parents */
    CheckPath(L"A\\X\\K", 0, 3, STATUS_SUCCESS);
    CheckPath(L"B\\X\\K", 0, 6, STATUS_SUCCESS);
    CheckPath(L"a\\x\\k", 0, 3, STATUS_SUCCESS);
    CheckPath(L"A\\X", 0, 2, STATUS_SUCCESS);
    CheckPath(L"B\\X", 0, 5, STATUS_SUCCESS);
    CheckPath(L"A\\X\\Missing", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    CheckPath(L"A\\Missing\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    CheckPath(L"X\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);

    /* A deleted key is not found any more, a new one is */
    DeleteKey(L"A\\X\\K", 0);
    CheckPath(L"A\\X\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    CheckPath(L"B\\X\\K", 0, 6, STATUS_SUCCESS);
    NtClose(CreateKey(RootKey, L"A\\X\\K", 0, 7));
    CheckPath(L"A\\X\\K", 0, 7, STATUS_SUCCESS);

    /* A symbolic link in the middle and at the end of the path */
    NtClose(CreateKey(RootKey, L"L", 0, 8));
    Key = CreateKey(RootKey, L"L\\Link", REG_OPTION_CREATE_LINK, 0);
    Status = NtSetValueKey(Key, &LinkValueName, 0, 6 /* REG_LINK */, (PVOID)LinkTarget,
                           sizeof(LinkTarget) - sizeof(UNICODE_NULL));
    ok_ntstatus(Status, STATUS_SUCCESS);
    CheckPath(L"L\\Link\\X\\K", 0, 7, STATUS_SUCCESS);
    CheckPath(L"L\\Link", 0, 1, STATUS_SUCCESS);
    NtClose(Key);
    CheckPath(L"L\\Link\\X\\K", 0, 7, STATUS_SUCCESS);
    CheckPath(L"L\\Link", 0, 1, STATUS_SUCCESS);
    CheckPath(L"L\\Link", OBJ_OPENLINK, 0, STATUS_SUCCESS);
    CheckPath(L"L\\Link\\Missing", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    DeleteKey(L"L\\Link", OBJ_OPENLINK);
    CheckPath(L"L\\Link\\X\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    CheckPath(L"A\\X\\K", 0, 7, STATUS_SUCCESS);

    /* Rename a key in the middle of the path */
    Status = OpenKey(&KeyB, RootKey, L"B", 0);
    ok_ntstatus(Status, STATUS_SUCCESS);
    Status = NtRenameKey(KeyB, &NewName);
    ok_ntstatus(Status, STATUS_SUCCESS);
    NtClose(KeyB);
    if (NT_SUCCESS(Status))
    {
        CheckPath(L"B\\X\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
        CheckPath(L"C\\X\\K", 0, 6, STATUS_SUCCESS);
        DeleteKey(L"C\\X\\K", 0);
        DeleteKey(L"C\\X", 0);
        DeleteKey(L"C", 0);
        CheckPath(L"C\\X\\K", 0, 0, STATUS_OBJECT_NAME_NOT_FOUND);
    }

    Test_Speed();

    DeleteKey(L"L", 0);
    DeleteKey(L"A\\X\\K", 0);
    DeleteKey(L"A\\X", 0);
    DeleteKey(L"A", 0);
    NtDeleteKey(RootKey);
    NtClose(RootKey);
}
