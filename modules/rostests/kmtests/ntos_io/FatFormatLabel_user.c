/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     The label given to a FAT format is the label of the volume
 * COPYRIGHT:   Copyright 2026 ReactOS Developers
 *
 * FAT keeps the volume label in a root directory entry with the volume label
 * attribute; the copy in the boot sector is not what the file system reports.
 * The test formats the dedicated 255 MiB NTFS test partition as FAT with a
 * label, reads the label back, then formats the partition back to NTFS.
 */

#include <kmt_test.h>
#include <fmifs/fmifs.h>
#include "NtfsFslib_user.h"

typedef VOID (NTAPI *FORMAT_EX)(PWCHAR, FMIFS_MEDIA_FLAG, PWCHAR, PWCHAR,
                               BOOLEAN, ULONG, PFMIFSCALLBACK);

static BOOLEAN FormatDone;

static BOOLEAN NTAPI
FormatCallback(CALLBACKCOMMAND Command, ULONG SubAction, PVOID Argument)
{
    UNREFERENCED_PARAMETER(SubAction);
    if (Command == DONE)
        FormatDone = *(PBOOLEAN)Argument;
    return TRUE;
}

START_TEST(FatFormatLabel)
{
    WCHAR Root[4], Volume[16], Label[64], FileSystem[32];
    HMODULE Module;
    FORMAT_EX FormatEx;

    if (!NtfsKmtFindFormatVolume(Root, Volume))
    {
        skip(FALSE, "No dedicated KMTNTFS format fixture\n");
        return;
    }
    Module = LoadLibraryW(L"fmifs.dll");
    ok(Module != NULL, "Cannot load fmifs.dll: %lu\n", GetLastError());
    if (Module == NULL)
        return;
    FormatEx = (FORMAT_EX)GetProcAddress(Module, "FormatEx");
    ok(FormatEx != NULL, "No FormatEx entry point\n");
    if (FormatEx == NULL)
    {
        FreeLibrary(Module);
        return;
    }

    /* FAT labels are stored in upper case */
    FormatDone = FALSE;
    FormatEx(Root, FMIFS_HARDDISK, L"FAT", L"KmtFat", TRUE, 0, FormatCallback);
    ok(FormatDone, "Cannot format %ls as FAT\n", Root);
    if (FormatDone)
    {
        Label[0] = FileSystem[0] = 0;
        ok(GetVolumeInformationW(Root, Label, RTL_NUMBER_OF(Label), NULL, NULL, NULL,
                                 FileSystem, RTL_NUMBER_OF(FileSystem)),
           "Cannot query %ls: %lu\n", Root, GetLastError());
        ok(!wcscmp(FileSystem, L"FAT"), "File system is %ls\n", FileSystem);
        ok(!wcscmp(Label, L"KMTFAT"), "Label is '%ls', expected 'KMTFAT'\n", Label);
    }

    FormatDone = FALSE;
    FormatEx(Root, FMIFS_HARDDISK, L"NTFS", L"KMTNTFS", TRUE, 4096, FormatCallback);
    ok(FormatDone, "Cannot format %ls back to NTFS\n", Root);
    FreeLibrary(Module);
}
