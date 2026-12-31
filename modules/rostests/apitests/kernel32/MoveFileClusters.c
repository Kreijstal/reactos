/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test FSCTL_MOVE_FILE, as a defragmenter uses it
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#include <winioctl.h>
#include <strsafe.h>

static
LONGLONG
FirstCluster(
    _In_ HANDLE File)
{
    STARTING_VCN_INPUT_BUFFER Input = { { { 0 } } };
    RETRIEVAL_POINTERS_BUFFER Pointers;
    DWORD Size;

    if (!DeviceIoControl(File, FSCTL_GET_RETRIEVAL_POINTERS, &Input, sizeof(Input),
                         &Pointers, sizeof(Pointers), &Size, NULL) &&
        GetLastError() != ERROR_MORE_DATA)
    {
        return -1;
    }
    return Pointers.ExtentCount != 0 ? Pointers.Extents[0].Lcn.QuadPart : -1;
}

/* A free cluster in the last part of the first 64 K that are looked at */
static
LONGLONG
FreeCluster(
    _In_ HANDLE Volume)
{
    static union
    {
        VOLUME_BITMAP_BUFFER Bitmap;
        UCHAR Bytes[FIELD_OFFSET(VOLUME_BITMAP_BUFFER, Buffer) + 0x2000];
    } u;
    STARTING_LCN_INPUT_BUFFER Input = { { { 0 } } };
    LONGLONG Bit;
    DWORD Size;

    if (!DeviceIoControl(Volume, FSCTL_GET_VOLUME_BITMAP, &Input, sizeof(Input), &u, sizeof(u), &Size, NULL) &&
        GetLastError() != ERROR_MORE_DATA)
    {
        return -1;
    }
    for (Bit = min(u.Bitmap.BitmapSize.QuadPart, 0x2000 * 8) - 1; Bit > 0; Bit--)
    {
        if (!(u.Bitmap.Buffer[Bit / 8] & (1 << (Bit % 8))))
            return u.Bitmap.StartingLcn.QuadPart + Bit;
    }
    return -1;
}

static
void
Test_Volume(
    _In_ WCHAR Letter,
    _In_ PCWSTR FileSystem)
{
    WCHAR VolumeName[] = L"\\\\.\\X:", FileName[] = L"X:\\MoveFileClusters.tmp";
    static UCHAR Data[0x10000], Read[0x10000];
    MOVE_FILE_DATA Move;
    HANDLE Volume, File;
    LONGLONG Before, Target;
    DWORD Size, i;
    int Round;
    BOOL Ret;

    VolumeName[4] = Letter;
    FileName[0] = Letter;
    for (i = 0; i < sizeof(Data); i++)
        Data[i] = (UCHAR)(i * 7 + (i >> 8));

    Volume = CreateFileW(VolumeName, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, 0, NULL);
    if (Volume == INVALID_HANDLE_VALUE)
    {
        skip("%lc: cannot be opened (%lu)\n", Letter, GetLastError());
        return;
    }
    File = CreateFileW(FileName, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL,
                       CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        skip("%lc: no file can be made (%lu)\n", Letter, GetLastError());
        CloseHandle(Volume);
        return;
    }
    ok(WriteFile(File, Data, sizeof(Data), &Size, NULL) && Size == sizeof(Data), "Error %lu\n", GetLastError());
    ok(FlushFileBuffers(File), "Error %lu\n", GetLastError());

    /* In a 32-bit program there is a gap behind the handle: its contents do not matter */
    for (Round = 0; Round < 2; Round++)
    {
        Before = FirstCluster(File);
        Target = FreeCluster(Volume);
        ok(Before != -1 && Target != -1, "%lc (%ls): first cluster %I64d, free one %I64d\n",
           Letter, FileSystem, Before, Target);
        if (Before == -1 || Target == -1)
            break;

        FillMemory(&Move, sizeof(Move), Round ? 0xCC : 0);
        Move.FileHandle = File;
        Move.StartingVcn.QuadPart = 0;
        Move.StartingLcn.QuadPart = Target;
        Move.ClusterCount = 1;
        Ret = DeviceIoControl(Volume, FSCTL_MOVE_FILE, &Move, sizeof(Move), NULL, 0, &Size, NULL);
        ok(Ret, "%lc (%ls), round %d: FSCTL_MOVE_FILE failed with %lu\n", Letter, FileSystem, Round, GetLastError());
        if (Ret)
        {
            ok(FirstCluster(File) == Target, "%lc (%ls), round %d: first cluster %I64d, expected %I64d\n",
               Letter, FileSystem, Round, FirstCluster(File), Target);
        }
    }

    SetFilePointer(File, 0, NULL, FILE_BEGIN);
    ok(ReadFile(File, Read, sizeof(Read), &Size, NULL) && Size == sizeof(Read), "Error %lu\n", GetLastError());
    ok(!memcmp(Data, Read, sizeof(Data)), "%lc (%ls): the data changed\n", Letter, FileSystem);

    CloseHandle(File);
    CloseHandle(Volume);
}

START_TEST(MoveFileClusters)
{
    WCHAR Root[] = L"X:\\", FileSystem[16];
    int Found = 0;

    for (Root[0] = L'C'; Root[0] <= L'Z'; Root[0]++)
    {
        if (GetDriveTypeW(Root) != DRIVE_FIXED ||
            !GetVolumeInformationW(Root, NULL, 0, NULL, NULL, NULL, FileSystem, _countof(FileSystem)))
        {
            continue;
        }
        if (_wcsicmp(FileSystem, L"NTFS") && _wcsnicmp(FileSystem, L"FAT", 3))
            continue;
        trace("%lc: %ls\n", Root[0], FileSystem);
        Test_Volume(Root[0], FileSystem);
        Found++;
    }
    if (!Found)
        skip("No NTFS or FAT volume on a disk\n");
}
