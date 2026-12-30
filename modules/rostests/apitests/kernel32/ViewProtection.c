/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the protection of pages in views of shared memory
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "precomp.h"

#define PAGES 16

enum { TOUCH_NONE, TOUCH_READ, TOUCH_WRITE, TOUCH_COUNT };
static const char *s_Touch[] = { "untouched", "read", "written" };

static DWORD QueryProtect(PVOID pv)
{
    MEMORY_BASIC_INFORMATION Info;

    if (!VirtualQuery(pv, &Info, sizeof(Info)) || (Info.State != MEM_COMMIT))
        return 0;
    return Info.Protect;
}

static BOOL CanRead(volatile BYTE *pb)
{
    _SEH2_TRY
    {
        (void)*pb;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;
    return TRUE;
}

static BOOL CanWrite(volatile BYTE *pb)
{
    _SEH2_TRY
    {
        *pb = 0x55;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return FALSE);
    }
    _SEH2_END;
    return TRUE;
}

static void Touch(volatile BYTE *pb, int How)
{
    if (How == TOUCH_READ)
        CanRead(pb);
    else if (How == TOUCH_WRITE)
        CanWrite(pb);
}

/* The protection a view has from the start */
static void Test_Map(DWORD Access, DWORD Protect)
{
    HANDLE hSection;
    PBYTE pb;
    int How;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, PAGES * 4096, NULL);
    ok(hSection != NULL, "No section: %lu\n", GetLastError());

    for (How = 0; How < TOUCH_COUNT; How++)
    {
        /* Pages that another view brought in are touched here for the first time */
        pb = MapViewOfFile(hSection, Access, 0, 0, 0);
        ok(pb != NULL, "No view: %lu\n", GetLastError());
        if (!pb)
            break;
        if ((How != TOUCH_WRITE) || (Protect != PAGE_READONLY))
        {
            Touch(pb, How);
            /* A page that was copied is an ordinary one */
            if ((How == TOUCH_WRITE) && (Protect == PAGE_WRITECOPY))
                ok(QueryProtect(pb) == PAGE_READWRITE, "%lx, copied: got %lx\n", Protect, QueryProtect(pb));
            else
                ok(QueryProtect(pb) == Protect, "%lx, %s: got %lx\n", Protect, s_Touch[How], QueryProtect(pb));
        }
        ok(QueryProtect(pb + 4096) == Protect, "%lx, next page: got %lx\n", Protect, QueryProtect(pb + 4096));
        UnmapViewOfFile(pb);
    }
    CloseHandle(hSection);
}

/* One page gets another protection */
static void Test_Change(int How, DWORD Protect, BOOL Read, BOOL Write)
{
    BOOL Execute = (Protect & (PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)) != 0;
    DWORD Before = Execute ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE;
    HANDLE hSection;
    PBYTE pb, pbPage;
    DWORD Old = 0xDEAD;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_WRITE | (Execute ? FILE_MAP_EXECUTE : 0), 0, 0, 0);
    ok(pb != NULL, "No view: %lu\n", GetLastError());
    pbPage = pb + 3 * 4096;
    Touch(pbPage, How);

    ok(VirtualProtect(pbPage, 4096, Protect, &Old), "%s to %lx: failed, %lu\n", s_Touch[How], Protect, GetLastError());
    ok(Old == Before, "%s to %lx: old protection %lx\n", s_Touch[How], Protect, Old);
    ok(QueryProtect(pbPage) == Protect, "%s to %lx: got %lx\n", s_Touch[How], Protect, QueryProtect(pbPage));
    ok(CanRead(pbPage) == Read, "%s to %lx: read %d\n", s_Touch[How], Protect, !Read);
    ok(CanWrite(pbPage) == Write, "%s to %lx: write %d\n", s_Touch[How], Protect, !Write);
    ok(QueryProtect(pbPage) == Protect, "%s to %lx: then got %lx\n", s_Touch[How], Protect, QueryProtect(pbPage));

    /* Its neighbors keep theirs */
    ok(QueryProtect(pbPage - 4096) == Before, "Page before: %lx\n", QueryProtect(pbPage - 4096));
    ok(QueryProtect(pbPage + 4096) == Before, "Page after: %lx\n", QueryProtect(pbPage + 4096));
    ok(CanWrite(pbPage - 4096) && CanWrite(pbPage + 4096), "The neighbors changed\n");

    /* And back */
    Old = 0xDEAD;
    ok(VirtualProtect(pbPage, 4096, PAGE_READWRITE, &Old), "%s from %lx: failed, %lu\n", s_Touch[How], Protect, GetLastError());
    ok(Old == Protect, "%s from %lx: old protection %lx\n", s_Touch[How], Protect, Old);
    ok(CanWrite(pbPage), "%s from %lx: not writable\n", s_Touch[How], Protect);
    if (How == TOUCH_WRITE)
        ok(*pbPage == 0x55, "The contents changed\n");
    ok(QueryProtect(pbPage) == PAGE_READWRITE, "%s from %lx: got %lx\n", s_Touch[How], Protect, QueryProtect(pbPage));

    UnmapViewOfFile(pb);
    CloseHandle(hSection);
}

/* A view cannot get more access than it was mapped with */
static void Test_Allowed(HANDLE hFile, DWORD SectionProtect)
{
    static const struct
    {
        DWORD Access, Protect;
        BOOL ReadWrite, WriteCopy, ExecuteRead;
    } Views[] =
    {
        { FILE_MAP_READ, PAGE_READONLY, FALSE, TRUE, FALSE },
        { FILE_MAP_COPY, PAGE_WRITECOPY, FALSE, TRUE, FALSE },
        { FILE_MAP_WRITE, PAGE_READWRITE, TRUE, TRUE, FALSE },
        { FILE_MAP_READ | FILE_MAP_EXECUTE, PAGE_EXECUTE_READ, FALSE, TRUE, TRUE },
    };
    MEMORY_BASIC_INFORMATION Info;
    HANDLE hSection;
    PBYTE pb;
    DWORD Old;
    int i, Whole;
    BOOL Ret;

    hSection = CreateFileMappingW(hFile, NULL, SectionProtect, 0, PAGES * 4096, NULL);
    ok(hSection != NULL, "No section: %lu\n", GetLastError());
    for (i = 0; i < ARRAYSIZE(Views); i++)
    {
        if ((Views[i].Access == FILE_MAP_WRITE) && (SectionProtect == PAGE_EXECUTE_READ))
            continue;

        for (Whole = 0; Whole < 2; Whole++)
        {
            SIZE_T Size = Whole ? PAGES * 4096 : 4096;

            pb = MapViewOfFile(hSection, Views[i].Access, 0, 0, 0);
            ok(pb != NULL, "%d: no view: %lu\n", i, GetLastError());
            if (!pb)
                continue;
            CanRead(pb);

            ok(VirtualProtect(pb, Size, PAGE_READONLY, &Old), "%d: %lu\n", i, GetLastError());

            SetLastError(0xDEAD);
            Ret = VirtualProtect(pb, Size, PAGE_READWRITE, &Old);
            ok(Ret == Views[i].ReadWrite, "%d: PAGE_READWRITE: %d\n", i, Ret);
            if (!Ret)
                ok(GetLastError() == ERROR_INVALID_PARAMETER, "%d: error %lu\n", i, GetLastError());
            SetLastError(0xDEAD);
            Ret = VirtualProtect(pb, Size, PAGE_EXECUTE_READ, &Old);
            ok(Ret == Views[i].ExecuteRead, "%d: PAGE_EXECUTE_READ: %d\n", i, Ret);
            Ret = VirtualProtect(pb, Size, PAGE_WRITECOPY, &Old);
            ok(Ret == Views[i].WriteCopy, "%d: PAGE_WRITECOPY: %d\n", i, Ret);

            VirtualQuery(pb, &Info, sizeof(Info));
            ok(Info.AllocationProtect == Views[i].Protect, "%d: allocation protection %lx\n", i, Info.AllocationProtect);
            UnmapViewOfFile(pb);
        }
    }
    CloseHandle(hSection);
}

static void Test_Overlap(HANDLE hFile);
static void Test_CopiedPages(HANDLE hFile);

static void Test_File(void)
{
    WCHAR Path[MAX_PATH], File[MAX_PATH];
    HANDLE hFile;

    GetTempPathW(ARRAYSIZE(Path), Path);
    GetTempFileNameW(Path, L"vpr", 0, File);
    hFile = CreateFileW(File, GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    ok(hFile != INVALID_HANDLE_VALUE, "No file: %lu\n", GetLastError());
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    SetFilePointer(hFile, PAGES * 4096, NULL, FILE_BEGIN);
    SetEndOfFile(hFile);
    Test_Allowed(hFile, PAGE_EXECUTE_READWRITE);
    Test_Allowed(hFile, PAGE_EXECUTE_READ);
    Test_Overlap(hFile);
    Test_CopiedPages(hFile);
    CloseHandle(hFile);
}

static DWORD ReadException(volatile BYTE *pb)
{
    _SEH2_TRY
    {
        (void)*pb;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;
    return 0;
}

static void Test_Guard(int How)
{
    HANDLE hSection;
    PBYTE pb;
    DWORD Old;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_WRITE, 0, 0, 0);
    Touch(pb, How);
    ok(VirtualProtect(pb, 4096, PAGE_READWRITE | PAGE_GUARD, &Old), "%s: %lu\n", s_Touch[How], GetLastError());
    ok_hex(QueryProtect(pb), PAGE_READWRITE | PAGE_GUARD);
    ok_hex(ReadException(pb), STATUS_GUARD_PAGE_VIOLATION);
    ok_hex(QueryProtect(pb), PAGE_READWRITE);
    ok_hex(ReadException(pb), 0);
    ok(CanWrite(pb), "%s: not writable\n", s_Touch[How]);
    UnmapViewOfFile(pb);
    CloseHandle(hSection);
}

/* Pages of the section that nobody committed */
static void Test_Reserved(void)
{
    HANDLE hSection;
    PBYTE pb;
    DWORD Old;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_WRITE, 0, 0, 0);
    ok(pb != NULL, "No view: %lu\n", GetLastError());
    ok(!VirtualProtect(pb, 4096, PAGE_READONLY, &Old), "It worked without memory\n");
    ok(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READWRITE) == pb, "Commit failed: %lu\n", GetLastError());
    ok(VirtualProtect(pb, 4096, PAGE_READONLY, &Old), "Failed: %lu\n", GetLastError());
    ok(!VirtualProtect(pb, 8192, PAGE_READONLY, &Old), "It worked with one page of two\n");
    ok(!CanWrite(pb), "It is writable\n");
    UnmapViewOfFile(pb);
    CloseHandle(hSection);
}

/* Committing a page of a view again gives it a new protection */
static void Test_Commit(DWORD Reserve, int How)
{
    HANDLE hSection;
    PBYTE pb;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | Reserve, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_WRITE, 0, 0, 0);
    ok(pb != NULL, "No view: %lu\n", GetLastError());
    if (Reserve)
        ok(VirtualAlloc(pb, 8192, MEM_COMMIT, PAGE_READWRITE) == pb, "Commit failed: %lu\n", GetLastError());
    Touch(pb, How);
    ok(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READONLY) == pb, "%s: %lu\n", s_Touch[How], GetLastError());
    ok_hex(QueryProtect(pb), PAGE_READONLY);
    ok(!CanWrite(pb), "%s: it is writable\n", s_Touch[How]);
    ok_hex(QueryProtect(pb + 4096), PAGE_READWRITE);
    ok(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_READWRITE) == pb, "%s: %lu\n", s_Touch[How], GetLastError());
    ok_hex(QueryProtect(pb), PAGE_READWRITE);
    ok(CanWrite(pb), "%s: it is not writable\n", s_Touch[How]);
    SetLastError(0xDEAD);
    ok(VirtualAlloc(pb, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE) == NULL, "%s: more access than the view\n", s_Touch[How]);
    ok(GetLastError() == ERROR_INVALID_PARAMETER, "%s: error %lu\n", s_Touch[How], GetLastError());
    UnmapViewOfFile(pb);
    CloseHandle(hSection);
}

/* A page that was copied belongs to the process alone */
static void Test_Copied(void)
{
    HANDLE hSection;
    PBYTE pb;
    DWORD Old;

    hSection = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_COPY, 0, 0, 0);
    ok(CanWrite(pb), "Not writable\n");
    ok(VirtualProtect(pb, 4096, PAGE_READONLY, &Old), "Failed: %lu\n", GetLastError());
    ok_hex(Old, PAGE_READWRITE);
    ok_hex(QueryProtect(pb), PAGE_READONLY);
    ok(!CanWrite(pb), "It is writable\n");
    ok(VirtualProtect(pb, 4096, PAGE_NOACCESS, &Old), "Failed: %lu\n", GetLastError());
    ok(!CanRead(pb), "It is readable\n");
    ok(VirtualProtect(pb, 4096, PAGE_WRITECOPY, &Old), "Failed: %lu\n", GetLastError());
    ok(CanWrite(pb), "Not writable\n");
    ok_hex(pb[0], 0x55);
    ok_hex(QueryProtect(pb), PAGE_READWRITE);
    UnmapViewOfFile(pb);
    CloseHandle(hSection);
}

/* A range that starts within pages that have the new protection already */
static void Test_Overlap(HANDLE hFile)
{
    HANDLE hSection;
    PBYTE pb;
    DWORD Old;
    int i;

    hSection = CreateFileMappingW(hFile, NULL, PAGE_READWRITE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_WRITE, 0, 0, 0);
    ok(pb != NULL, "No view: %lu\n", GetLastError());
    if (pb)
    {
        for (i = 0; i < PAGES; i++)
            CanWrite(pb + i * 4096);

        ok(VirtualProtect(pb, 4 * 4096, PAGE_READONLY, &Old), "Failed: %lu\n", GetLastError());
        ok(VirtualProtect(pb + 2 * 4096, 4 * 4096, PAGE_READONLY, &Old), "Failed: %lu\n", GetLastError());
        ok_hex(Old, PAGE_READONLY);
        for (i = 0; i < PAGES; i++)
        {
            DWORD Protect = (i < 6) ? PAGE_READONLY : PAGE_READWRITE;

            ok(QueryProtect(pb + i * 4096) == Protect, "Page %d: got %lx\n", i, QueryProtect(pb + i * 4096));
            ok(CanWrite(pb + i * 4096) == (i >= 6), "Page %d: writable %d\n", i, i < 6);
        }
        UnmapViewOfFile(pb);
    }
    CloseHandle(hSection);
}

/* Of three pages, the process has its own copy of the second one */
static void Test_CopiedRange(PBYTE pb, DWORD Protect)
{
    DWORD Old;

    ok(CanRead(pb) && CanWrite(pb + 4096), "No access\n");
    ok_hex(QueryProtect(pb), PAGE_WRITECOPY);
    ok_hex(QueryProtect(pb + 4096), PAGE_READWRITE);

    ok(VirtualProtect(pb, 3 * 4096, PAGE_READONLY, &Old), "Failed: %lu\n", GetLastError());
    ok_hex(Old, PAGE_WRITECOPY);
    ok_hex(QueryProtect(pb + 4096), PAGE_READONLY);
    ok(!CanWrite(pb + 4096), "It is writable\n");

    /* Only pages that are not copied yet are copied by a write */
    ok(VirtualProtect(pb, 3 * 4096, Protect, &Old), "Failed: %lu\n", GetLastError());
    ok_hex(Old, PAGE_READONLY);
    ok_hex(QueryProtect(pb), PAGE_WRITECOPY);
    ok_hex(QueryProtect(pb + 4096), PAGE_READWRITE);
    ok_hex(QueryProtect(pb + 2 * 4096), PAGE_WRITECOPY);
    ok_hex(pb[4096], 0x55);

    ok(CanWrite(pb) && CanWrite(pb + 4096) && CanWrite(pb + 2 * 4096), "Not writable\n");
    ok(VirtualProtect(pb, 3 * 4096, Protect, &Old), "Failed: %lu\n", GetLastError());
    ok_hex(Old, PAGE_READWRITE);
    ok_hex(QueryProtect(pb), PAGE_READWRITE);
    ok_hex(QueryProtect(pb + 2 * 4096), PAGE_READWRITE);
}

static void Test_CopiedPages(HANDLE hFile)
{
    static BYTE ImageData[5 * 4096] = { 1 };
    HANDLE hSection;
    PBYTE pb;

    hSection = CreateFileMappingW(hFile, NULL, PAGE_READWRITE, 0, PAGES * 4096, NULL);
    pb = MapViewOfFile(hSection, FILE_MAP_COPY, 0, 0, 0);
    ok(pb != NULL, "No view: %lu\n", GetLastError());
    if (pb)
    {
        Test_CopiedRange(pb, PAGE_WRITECOPY);
        UnmapViewOfFile(pb);
    }
    CloseHandle(hSection);

    /* The whole pages in the data of this program */
    if (hFile != INVALID_HANDLE_VALUE)
        Test_CopiedRange((PBYTE)(((ULONG_PTR)ImageData + 4095) & ~(ULONG_PTR)4095), PAGE_READWRITE);
}

START_TEST(ViewProtection)
{
    int How;

    /* These come first, the others can crash a system that lacks the checks */
    Test_Allowed(INVALID_HANDLE_VALUE, PAGE_EXECUTE_READWRITE);
    Test_File();
    Test_Reserved();

    Test_Map(FILE_MAP_READ, PAGE_READONLY);
    Test_Map(FILE_MAP_WRITE, PAGE_READWRITE);
    Test_Map(FILE_MAP_COPY, PAGE_WRITECOPY);
    Test_Map(FILE_MAP_WRITE | FILE_MAP_EXECUTE, PAGE_EXECUTE_READWRITE);

    for (How = 0; How < TOUCH_COUNT; How++)
    {
        Test_Change(How, PAGE_READONLY, TRUE, FALSE);
        Test_Change(How, PAGE_NOACCESS, FALSE, FALSE);
        Test_Change(How, PAGE_EXECUTE_READ, TRUE, FALSE);
        Test_Change(How, PAGE_EXECUTE_READWRITE, TRUE, TRUE);
        Test_Guard(How);
        Test_Commit(0, How);
        Test_Commit(SEC_RESERVE, How);
    }
    Test_Copied();
    Test_Overlap(INVALID_HANDLE_VALUE);
    Test_CopiedPages(INVALID_HANDLE_VALUE);
}
