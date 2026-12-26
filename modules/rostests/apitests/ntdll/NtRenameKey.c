/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for NtRenameKey with keys below the renamed one
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

static HANDLE RootKey;
static UNICODE_STRING IdName = RTL_CONSTANT_STRING(L"Id");

static NTSTATUS OpenKey(PHANDLE Key, PCWSTR Name)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE, RootKey, NULL);
    return NtOpenKey(Key, KEY_ALL_ACCESS, &ObjectAttributes);
}

static HANDLE CreateKey(PCWSTR Name, ULONG Id)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    UNICODE_STRING NameString;
    ULONG Disposition = 0;
    NTSTATUS Status;
    HANDLE Key;

    RtlInitUnicodeString(&NameString, Name);
    InitializeObjectAttributes(&ObjectAttributes, &NameString, OBJ_CASE_INSENSITIVE, RootKey, NULL);
    Status = NtCreateKey(&Key, KEY_ALL_ACCESS, &ObjectAttributes, 0, NULL, REG_OPTION_VOLATILE, &Disposition);
    ok(Status == STATUS_SUCCESS, "Creating %S failed, Status 0x%lx\n", Name, Status);
    if (!NT_SUCCESS(Status))
        return NULL;
    ok(Disposition == 1 /* REG_CREATED_NEW_KEY */, "%S: disposition %lu\n", Name, Disposition);
    Status = NtSetValueKey(Key, &IdName, 0, 4 /* REG_DWORD */, &Id, sizeof(Id));
    ok_ntstatus(Status, STATUS_SUCCESS);
    return Key;
}

/* Id 0 means that there must be no such key */
static void CheckKey_(int Line, PCWSTR Name, ULONG Id)
{
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 16];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PVOID)Buffer;
    NTSTATUS Status;
    HANDLE Key;
    ULONG Length;

    Status = OpenKey(&Key, Name);
    ok_(__FILE__, Line)(Status == (Id ? STATUS_SUCCESS : STATUS_OBJECT_NAME_NOT_FOUND),
                        "%S: Status 0x%lx\n", Name, Status);
    if (!NT_SUCCESS(Status))
        return;
    Status = NtQueryValueKey(Key, &IdName, KeyValuePartialInformation, Info, sizeof(Buffer), &Length);
    ok_(__FILE__, Line)(Status == STATUS_SUCCESS, "%S: query Status 0x%lx\n", Name, Status);
    if (NT_SUCCESS(Status))
        ok_(__FILE__, Line)(*(PULONG)Info->Data == Id, "%S: got key %lu, expected %lu\n",
                            Name, *(PULONG)Info->Data, Id);
    NtClose(Key);
}
#define CheckKey(Name, Id) CheckKey_(__LINE__, Name, Id)

static void DeleteKey(PCWSTR Name)
{
    NTSTATUS Status;
    HANDLE Key;

    Status = OpenKey(&Key, Name);
    ok(Status == STATUS_SUCCESS, "Opening %S failed, Status 0x%lx\n", Name, Status);
    if (NT_SUCCESS(Status))
    {
        Status = NtDeleteKey(Key);
        ok(Status == STATUS_SUCCESS, "Deleting %S failed, Status 0x%lx\n", Name, Status);
        NtClose(Key);
    }
}

START_TEST(NtRenameKey)
{
    UNICODE_STRING NewName = RTL_CONSTANT_STRING(L"New");
    HANDLE OldKey, OpenSubKey;
    NTSTATUS Status;
    ULONG Round;

    RootKey = CreateKey(L"\\Registry\\Machine\\SOFTWARE\\RosTestNtRenameKey", 1);
    if (!RootKey)
    {
        skip("No key to test with\n");
        return;
    }

    for (Round = 1; Round <= 3; Round++)
    {
        OldKey = CreateKey(L"Old", Round * 10 + 1);
        NtClose(CreateKey(L"Old\\Sub", Round * 10 + 2));
        NtClose(CreateKey(L"Old\\Sub\\\x0416\x0436", Round * 10 + 3));
        OpenSubKey = CreateKey(L"Old\\Sub\\Open", Round * 10 + 4);

        /* The keys below move along, open or not */
        Status = NtRenameKey(OldKey, &NewName);
        ok_ntstatus(Status, STATUS_SUCCESS);
        CheckKey(L"Old", 0);
        CheckKey(L"Old\\Sub", 0);
        CheckKey(L"Old\\Sub\\Open", 0);
        CheckKey(L"New", Round * 10 + 1);
        CheckKey(L"New\\Sub", Round * 10 + 2);
        CheckKey(L"New\\Sub\\\x0416\x0436", Round * 10 + 3);
        CheckKey(L"New\\Sub\\Open", Round * 10 + 4);

        /* New keys with the old names are different ones */
        NtClose(CreateKey(L"Old", Round * 10 + 5));
        NtClose(CreateKey(L"Old\\Sub", Round * 10 + 6));
        CheckKey(L"Old\\Sub", Round * 10 + 6);
        CheckKey(L"New\\Sub", Round * 10 + 2);
        CheckKey(L"Old\\Sub\\Open", 0);
        DeleteKey(L"Old\\Sub");
        DeleteKey(L"Old");

        Status = NtDeleteKey(OpenSubKey);
        ok_ntstatus(Status, STATUS_SUCCESS);
        NtClose(OpenSubKey);
        DeleteKey(L"New\\Sub\\\x0416\x0436");
        DeleteKey(L"New\\Sub");
        CheckKey(L"New\\Sub", 0);
        Status = NtDeleteKey(OldKey);
        ok_ntstatus(Status, STATUS_SUCCESS);
        NtClose(OldKey);
        CheckKey(L"New", 0);
    }

    NtDeleteKey(RootKey);
    NtClose(RootKey);
}
