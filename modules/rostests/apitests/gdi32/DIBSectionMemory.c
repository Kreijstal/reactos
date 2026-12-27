/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that a program cannot take away memory that GDI uses
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"
#include <prntfont.h>
#include <ndk/exfuncs.h>
#include <d3dkmthk.h>
#include <ntgdi.h>

/* 64 KB of bits */
#define DIB_WIDTH  128
#define DIB_HEIGHT 128
#define DIB_SIZE   (DIB_WIDTH * DIB_HEIGHT * 4)

static volatile LONG s_Stop;
static PVOID s_pRace;
static DWORD s_StaticBits[DIB_WIDTH * DIB_HEIGHT];

static void InitInfo(BITMAPINFO *pbmi)
{
    ZeroMemory(pbmi, sizeof(*pbmi));
    pbmi->bmiHeader.biSize = sizeof(pbmi->bmiHeader);
    pbmi->bmiHeader.biWidth = DIB_WIDTH;
    pbmi->bmiHeader.biHeight = -DIB_HEIGHT;
    pbmi->bmiHeader.biPlanes = 1;
    pbmi->bmiHeader.biBitCount = 32;
    pbmi->bmiHeader.biCompression = BI_RGB;
}

static DWORD GetState(PVOID pv)
{
    MEMORY_BASIC_INFORMATION Info;

    if (!VirtualQuery(pv, &Info, sizeof(Info)))
        return 0;
    return Info.State;
}

static DWORD GetProtect(PVOID pv)
{
    MEMORY_BASIC_INFORMATION Info;

    if (!VirtualQuery(pv, &Info, sizeof(Info)))
        return 0;
    return Info.Protect;
}

/* Returns FALSE if the protection was changed, and changes it back then */
static BOOL RefusesProtection(PVOID pv, SIZE_T Size, DWORD Protect)
{
    DWORD Old;

    if (!VirtualProtect(pv, Size, Protect, &Old))
        return TRUE;
    VirtualProtect(pv, Size, PAGE_READWRITE, &Old);
    return FALSE;
}

static void TestProtection(PVOID pvBits)
{
    PBYTE pb = pvBits;
    DWORD Old;

    ok(RefusesProtection(pb, DIB_SIZE, PAGE_NOACCESS), "The bits were made inaccessible\n");
    ok(RefusesProtection(pb, DIB_SIZE, PAGE_READONLY), "The bits were made read-only\n");
    ok(RefusesProtection(pb + 8192, 1, PAGE_NOACCESS), "One page was made inaccessible\n");
    ok(RefusesProtection(pb + 8192, 1, PAGE_READWRITE | PAGE_GUARD), "One page was made a guard page\n");
    ok(VirtualProtect(pb, DIB_SIZE, PAGE_READWRITE, &Old), "The same protection failed: %lu\n", GetLastError());
    ok_hex(GetProtect(pb), PAGE_READWRITE);
}

static void TestDrawing(HBITMAP hbm, PDWORD pdwBits)
{
    HDC hdc = CreateCompatibleDC(NULL);
    HGDIOBJ hOld = SelectObject(hdc, hbm);

    ok_int(PatBlt(hdc, 0, 0, DIB_WIDTH, DIB_HEIGHT, WHITENESS), TRUE);
    GdiFlush();
    ok_hex(pdwBits[0] & 0xFFFFFF, 0xFFFFFF);
    ok_hex(pdwBits[DIB_WIDTH * DIB_HEIGHT - 1] & 0xFFFFFF, 0xFFFFFF);

    SelectObject(hdc, hOld);
    DeleteDC(hdc);
}

static void Test_Private(void)
{
    PBYTE pb;
    BITMAPINFO bmi;
    HBITMAP hbm;
    BOOL Freed;

    InitInfo(&bmi);
    hbm = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, (PVOID *)&pb, NULL, 0);
    ok(hbm != NULL, "CreateDIBSection failed\n");
    if (!hbm)
        return;

    TestProtection(pb);

    /* Committing the pages again would change their protection, too */
    ok(!VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READONLY) || (GetProtect(pb) == PAGE_READWRITE),
       "The first page was made read-only\n");
    if (GetProtect(pb) != PAGE_READWRITE)
        VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READWRITE);

    Freed = VirtualFree(pb + 4096, 4096, MEM_DECOMMIT);
    ok(!Freed, "A page was decommitted\n");
    if (Freed)
        VirtualAlloc(pb + 4096, 4096, MEM_COMMIT, PAGE_READWRITE);

    Freed = VirtualFree(pb, 0, MEM_RELEASE);
    ok(!Freed, "The bits were freed\n");
    if (Freed)
    {
        /* Never draw on this one, that is a crash of the system */
        pb = VirtualAlloc(pb, DIB_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        ok(pb != NULL, "The memory is gone\n");
    }

    if (pb)
        TestDrawing(hbm, (PDWORD)pb);

    ok_int(DeleteObject(hbm), TRUE);
    if (pb)
        ok_hex(GetState(pb), MEM_FREE);
}

static void Test_Section(HANDLE hSection, DWORD Offset)
{
    PBYTE pb, pbView;
    BITMAPINFO bmi;
    HBITMAP hbm;
    BOOL Unmapped;

    InitInfo(&bmi);
    hbm = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, (PVOID *)&pb, hSection, Offset);
    ok(hbm != NULL, "CreateDIBSection failed\n");
    if (!hbm)
        return;

    TestProtection((PBYTE)((ULONG_PTR)pb & ~0xFFF));

    pbView = (PBYTE)((ULONG_PTR)pb & ~0xFFFF);
    Unmapped = UnmapViewOfFile(pbView);
    ok(!Unmapped, "The view was unmapped\n");
    if (!Unmapped)
        TestDrawing(hbm, (PDWORD)pb);

    /* The view goes with the bitmap. Without it this is a failed assertion of a checked system */
    if (Unmapped)
        ok(MapViewOfFileEx(hSection, FILE_MAP_WRITE, 0, 0, DIB_SIZE, pbView) == pbView, "The view is gone: %lu\n", GetLastError());
    ok_int(DeleteObject(hbm), TRUE);
    ok_hex(GetState(pbView), MEM_FREE);
}

static void Test_Sections(void)
{
    WCHAR Path[MAX_PATH], File[MAX_PATH];
    HANDLE hFile, hSection;

    /* Shared memory */
    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 0x30000, NULL);
    ok(hSection != NULL, "No section\n");
    Test_Section(hSection, 0);
    Test_Section(hSection, 0x10000);
    Test_Section(hSection, 0x100);
    CloseHandle(hSection);

    /* A file */
    GetTempPathW(ARRAYSIZE(Path), Path);
    GetTempFileNameW(Path, L"dib", 0, File);
    hFile = CreateFileW(File, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "No file: %lu\n", GetLastError());
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    hSection = CreateFileMappingW(hFile, NULL, PAGE_READWRITE, 0, 0x30000, NULL);
    ok(hSection != NULL, "No section: %lu\n", GetLastError());
    if (hSection)
    {
        Test_Section(hSection, 0);
        Test_Section(hSection, 0x100);
        CloseHandle(hSection);
    }
    CloseHandle(hFile);
}

static void Test_MemoryDC(void)
{
    D3DKMT_CREATEDCFROMMEMORY Desc;
    D3DKMT_DESTROYDCFROMMEMORY Destroy;
    HDC hdc = CreateCompatibleDC(NULL);
    PBYTE pb;
    DWORD Old;

    /* The bitmap has the second and the third page */
    pb = VirtualAlloc(NULL, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ZeroMemory(&Desc, sizeof(Desc));
    Desc.pMemory = pb + 0x1000;
    Desc.Format = D3DDDIFMT_X8R8G8B8;
    Desc.Width = 32;
    Desc.Height = 64;
    Desc.Pitch = 32 * 4;
    Desc.hDeviceDc = hdc;
    ok_ntstatus(NtGdiDdDDICreateDCFromMemory(&Desc), STATUS_SUCCESS);

    ok(RefusesProtection(pb + 0x1000, 0x2000, PAGE_NOACCESS), "The bits were made inaccessible\n");
    if (VirtualFree(pb + 0x1000, 0x1000, MEM_DECOMMIT))
    {
        ok(0, "The bits were decommitted\n");
        VirtualAlloc(pb + 0x1000, 0x1000, MEM_COMMIT, PAGE_READWRITE);
    }

    /* The other pages are free to change */
    ok(VirtualProtect(pb, 0x1000, PAGE_NOACCESS, &Old), "The first page is held: %lu\n", GetLastError());
    ok(VirtualFree(pb + 0x3000, 0xD000, MEM_DECOMMIT), "The other pages are held: %lu\n", GetLastError());

    ok_int(PatBlt(Desc.hDc, 0, 0, 32, 64, WHITENESS), TRUE);
    GdiFlush();
    ok_hex(*(PDWORD)(pb + 0x2FFC) & 0xFFFFFF, 0xFFFFFF);

    Destroy.hDc = Desc.hDc;
    Destroy.hBitmap = Desc.hBitmap;
    ok_ntstatus(NtGdiDdDDIDestroyDCFromMemory(&Destroy), STATUS_SUCCESS);

    /* Now everything belongs to the program again */
    ok(VirtualProtect(pb + 0x1000, 0x2000, PAGE_READONLY, &Old), "The bits are still held: %lu\n", GetLastError());
    ok(VirtualFree(pb, 0, MEM_RELEASE), "The bits are still held: %lu\n", GetLastError());
    DeleteDC(hdc);
}

static int GetBits(HDC hdc, HBITMAP hbm, PVOID pvBits)
{
    BITMAPINFO bmi;

    InitInfo(&bmi);
    return GetDIBits(hdc, hbm, 0, DIB_HEIGHT, pvBits, &bmi, DIB_RGB_COLORS);
}

static void Test_StackBits(HDC hdc, HBITMAP hbm)
{
    /* Nobody has touched this part of the stack before */
    DWORD Bits[DIB_WIDTH * DIB_HEIGHT];

    ok_int(GetBits(hdc, hbm, Bits), DIB_HEIGHT);
}

static DWORD WINAPI RaceThread(PVOID Parameter)
{
    ULONG i;
    DWORD Old;

    for (i = 0; !s_Stop; i++)
    {
        switch (i % 3)
        {
            case 0:
                if (VirtualFree(s_pRace, 0, MEM_RELEASE))
                    VirtualAlloc(s_pRace, DIB_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                break;
            case 1:
                if (VirtualFree(s_pRace, DIB_SIZE, MEM_DECOMMIT))
                    VirtualAlloc(s_pRace, DIB_SIZE, MEM_COMMIT, PAGE_READWRITE);
                break;
            case 2:
                if (VirtualProtect(s_pRace, DIB_SIZE, PAGE_READONLY, &Old))
                    VirtualProtect(s_pRace, DIB_SIZE, PAGE_READWRITE, &Old);
                break;
        }
    }
    return i;
}

static void Test_GetDIBits(void)
{
    HDC hdc = CreateCompatibleDC(NULL);
    HBITMAP hbm = CreateBitmap(DIB_WIDTH, DIB_HEIGHT, 1, 32, NULL);
    ULONG i, Good = 0;
    HANDLE hThread;
    PVOID pv;

    /* Buffers in a program file, on the stack, in the heap, and memory that is read-only */
    ok_int(GetBits(hdc, hbm, s_StaticBits), DIB_HEIGHT);
    Test_StackBits(hdc, hbm);
    pv = HeapAlloc(GetProcessHeap(), 0, DIB_SIZE);
    ok_int(GetBits(hdc, hbm, pv), DIB_HEIGHT);
    ok(HeapFree(GetProcessHeap(), 0, pv), "HeapFree failed\n");
    pv = VirtualAlloc(NULL, DIB_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READONLY);
    ok_int(GetBits(hdc, hbm, pv), 0);
    ok(VirtualFree(pv, 0, MEM_RELEASE), "The buffer is still held: %lu\n", GetLastError());

    /* Another thread takes the buffer away all the time */
    s_pRace = VirtualAlloc(NULL, DIB_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    s_Stop = FALSE;
    hThread = CreateThread(NULL, 0, RaceThread, NULL, 0, NULL);
    for (i = 0; i < 5000; i++)
    {
        if (GetBits(hdc, hbm, s_pRace))
            Good++;
    }
    s_Stop = TRUE;
    WaitForSingleObject(hThread, INFINITE);
    CloseHandle(hThread);
    trace("GetDIBits worked %lu of %lu times\n", Good, i);
    ok(Good != 0, "GetDIBits never worked\n");
    ok(VirtualFree(s_pRace, 0, MEM_RELEASE), "The buffer is still held: %lu\n", GetLastError());

    DeleteObject(hbm);
    DeleteDC(hdc);
}

START_TEST(DIBSectionMemory)
{
    Test_Private();
    Test_Sections();
    Test_MemoryDC();
    Test_GetDIBits();
}
