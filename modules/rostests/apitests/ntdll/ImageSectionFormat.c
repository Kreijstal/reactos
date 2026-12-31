/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test which program files can be mapped as an image, and what is reported about them
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static UCHAR Buffer[0x1000];

/* Every image gets a new file: what was mapped once may stay in memory */
static HANDLE CreateImageFile(void)
{
    WCHAR TempPath[MAX_PATH], Path[MAX_PATH];
    HANDLE File;
    DWORD Written;

    GetTempPathW(_countof(TempPath), TempPath);
    GetTempFileNameW(TempPath, L"isf", 0, Path);
    File = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE, 0, NULL, CREATE_ALWAYS,
                       FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(File != INVALID_HANDLE_VALUE, "CreateFile failed: %lu\n", GetLastError());
    ok(WriteFile(File, Buffer, sizeof(Buffer), &Written, NULL), "WriteFile failed: %lu\n", GetLastError());
    return File;
}

static NTSTATUS CreateImage(PSECTION_IMAGE_INFORMATION Info)
{
    NTSTATUS Status;
    HANDLE Section;
    HANDLE File = CreateImageFile();

    Status = NtCreateSection(&Section, SECTION_QUERY | SECTION_MAP_READ, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File);
    if (NT_SUCCESS(Status))
    {
        if (Info)
        {
            FillMemory(Info, sizeof(*Info), 0xCC);
            Status = NtQuerySection(Section, SectionImageInformation, Info, sizeof(*Info), NULL);
            ok(Status == STATUS_SUCCESS, "NtQuerySection failed: 0x%lx\n", Status);
        }
        NtClose(Section);
    }
    CloseHandle(File);
    return Status;
}

static void CheckContents(void)
{
    NTSTATUS Status;
    HANDLE Section;
    HANDLE File = CreateImageFile();
    PUCHAR Base = NULL;
    SIZE_T ViewSize = 0;

    Status = NtCreateSection(&Section, SECTION_QUERY | SECTION_MAP_READ, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File);
    ok(Status == STATUS_SUCCESS, "NtCreateSection failed: 0x%lx\n", Status);
    if (!NT_SUCCESS(Status))
    {
        CloseHandle(File);
        return;
    }
    Status = NtMapViewOfSection(Section, NtCurrentProcess(), (PVOID *)&Base, 0, 0, NULL, &ViewSize, ViewShare, 0, PAGE_READONLY);
    ok(NT_SUCCESS(Status), "NtMapViewOfSection failed: 0x%lx\n", Status);
    if (NT_SUCCESS(Status))
    {
        ok(Base[0x300] == 0, "After the headers: 0x%x\n", Base[0x300]);
        ok(Base[0xfff] == 0, "End of the headers page: 0x%x\n", Base[0xfff]);
        ok(Base[0x1000] == 0x22, "Start of the section: 0x%x\n", Base[0x1000]);
        ok(Base[0x1040] == 0x33, "Data of the section: 0x%x\n", Base[0x1040]);
        ok(Base[0x1060] == 0x11, "After the data: 0x%x\n", Base[0x1060]);
        ok(Base[0x11ff] == 0x11, "End of the sector: 0x%x\n", Base[0x11ff]);
        ok(Base[0x1200] == 0, "After the sector: 0x%x\n", Base[0x1200]);
        NtUnmapViewOfSection(NtCurrentProcess(), Base);
    }
    NtClose(Section);
    CloseHandle(File);
}

START_TEST(ImageSectionFormat)
{
    SECTION_IMAGE_INFORMATION Info;
    PIMAGE_DOS_HEADER DosHeader = (PIMAGE_DOS_HEADER)Buffer;
    PIMAGE_NT_HEADERS NtHeaders = (PIMAGE_NT_HEADERS)(Buffer + 0x80);
    PIMAGE_SECTION_HEADER SectionHeader;
    PIMAGE_OS2_HEADER Os2Header = (PIMAGE_OS2_HEADER)NtHeaders;
    WORD Machine = RtlImageNtHeader(GetModuleHandleW(NULL))->FileHeader.Machine;
    NTSTATUS Status, Expected;
    UINT i;

    DosHeader->e_magic = IMAGE_DOS_SIGNATURE;
    DosHeader->e_lfanew = 0x80;
    NtHeaders->Signature = IMAGE_NT_SIGNATURE;
    NtHeaders->FileHeader.Machine = Machine;
    NtHeaders->FileHeader.NumberOfSections = 1;
    NtHeaders->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER);
    NtHeaders->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE | IMAGE_FILE_DLL;
    NtHeaders->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR_MAGIC;
    NtHeaders->OptionalHeader.ImageBase = 0x10000000;
    NtHeaders->OptionalHeader.SectionAlignment = 0x1000;
    NtHeaders->OptionalHeader.FileAlignment = 0x200;
    NtHeaders->OptionalHeader.MajorOperatingSystemVersion = 4;
    NtHeaders->OptionalHeader.MajorSubsystemVersion = 4;
    NtHeaders->OptionalHeader.SizeOfImage = 0x2000;
    NtHeaders->OptionalHeader.SizeOfHeaders = 0x400;
    NtHeaders->OptionalHeader.CheckSum = 0x12345678;
    NtHeaders->OptionalHeader.Subsystem = IMAGE_SUBSYSTEM_WINDOWS_CUI;
    NtHeaders->OptionalHeader.DllCharacteristics = IMAGE_DLLCHARACTERISTICS_NX_COMPAT;
    NtHeaders->OptionalHeader.NumberOfRvaAndSizes = IMAGE_NUMBEROF_DIRECTORY_ENTRIES;
    SectionHeader = IMAGE_FIRST_SECTION(NtHeaders);
    CopyMemory(SectionHeader->Name, ".text", 5);
    SectionHeader->Misc.VirtualSize = 0x1000;
    SectionHeader->VirtualAddress = 0x1000;
    SectionHeader->SizeOfRawData = 0x200;
    SectionHeader->PointerToRawData = 0x400;
    SectionHeader->Characteristics = IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;

    Status = CreateImage(&Info);
    ok(Status == STATUS_SUCCESS, "Good image: 0x%lx\n", Status);
    ok(Info.Machine == Machine, "Machine 0x%x\n", Info.Machine);
    ok(Info.DllCharacteristics == IMAGE_DLLCHARACTERISTICS_NX_COMPAT, "DllCharacteristics 0x%x\n", Info.DllCharacteristics);
    ok(Info.ImageFileSize == sizeof(Buffer), "ImageFileSize 0x%lx\n", Info.ImageFileSize);
#if (NTDDI_VERSION >= NTDDI_LONGHORN)
    ok(Info.CheckSum == 0x12345678, "CheckSum 0x%lx\n", Info.CheckSum);
#endif

    /* A section begins in the file at a multiple of 0x200, and is read up to one */
    SectionHeader->PointerToRawData = 0x440;
    SectionHeader->SizeOfRawData = 0x20;
    NtHeaders->OptionalHeader.SizeOfHeaders = 0x300;
    FillMemory(Buffer + 0x300, sizeof(Buffer) - 0x300, 0x11);
    FillMemory(Buffer + 0x400, 0x40, 0x22);
    FillMemory(Buffer + 0x440, 0x20, 0x33);
    CheckContents();

    /* The image has to be large enough for its sections */
    NtHeaders->OptionalHeader.SizeOfImage = 0x1000;
    Status = CreateImage(NULL);
    ok(Status == STATUS_INVALID_IMAGE_FORMAT, "SizeOfImage 0x1000: 0x%lx\n", Status);
    NtHeaders->OptionalHeader.SizeOfImage = 0x1001;
    Status = CreateImage(NULL);
    ok(Status == STATUS_SUCCESS, "SizeOfImage 0x1001: 0x%lx\n", Status);
    NtHeaders->OptionalHeader.SizeOfImage = 0x2000;

    /* Code for other processors, or for none */
    NtHeaders->FileHeader.Machine = 0xdead;
    Status = CreateImage(NULL);
    ok(Status == STATUS_INVALID_IMAGE_FORMAT, "Machine 0xdead: 0x%lx\n", Status);
    NtHeaders->FileHeader.Machine = IMAGE_FILE_MACHINE_UNKNOWN;
    Status = CreateImage(NULL);
    ok(Status == STATUS_INVALID_IMAGE_FORMAT, "Machine 0: 0x%lx\n", Status);
    NtHeaders->FileHeader.Machine = (Machine == IMAGE_FILE_MACHINE_I386) ? IMAGE_FILE_MACHINE_AMD64 : IMAGE_FILE_MACHINE_I386;
    Status = CreateImage(NULL);
    ok(Status == STATUS_INVALID_IMAGE_FORMAT, "Machine of the other header: 0x%lx\n", Status);
    NtHeaders->FileHeader.Machine = Machine;

    /* Older formats */
    NtHeaders->Signature = 0xdeadbeef;
    Status = CreateImage(NULL);
    ok(Status == STATUS_INVALID_IMAGE_PROTECT, "Signature 0xdeadbeef: 0x%lx\n", Status);
    Os2Header->ne_magic = IMAGE_OS2_SIGNATURE;
    for (i = 0; i < 8; i++)
    {
        Os2Header->ne_exetyp = i;
        Expected = (i == 2) ? STATUS_INVALID_IMAGE_WIN_16 :
                   (i == 5) ? STATUS_INVALID_IMAGE_PROTECT : STATUS_INVALID_IMAGE_NE_FORMAT;
        Status = CreateImage(NULL);
        ok(Status == Expected, "NE type %u: 0x%lx\n", i, Status);
    }
}
