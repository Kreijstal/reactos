/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests for NetShareEnum/GetInfo/Add/Del (served by srvsvc)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <stdio.h>
#include <lmcons.h>
#include <lmerr.h>
#include <lmapibuf.h>
#include <lmshare.h>

static const WCHAR TestShare[] = L"rostest_share";

static BOOL
FindShare0(PCWSTR Name)
{
    PSHARE_INFO_0 Info = NULL;
    DWORD Read = 0, Total = 0, i;
    NET_API_STATUS Status;
    BOOL Found = FALSE;

    Status = NetShareEnum(NULL, 0, (LPBYTE *)&Info, MAX_PREFERRED_LENGTH, &Read, &Total, NULL);
    ok(Status == NERR_Success, "NetShareEnum(0) returned %lu\n", Status);
    if (Status != NERR_Success)
        return FALSE;
    ok(Read == Total, "Read %lu, Total %lu\n", Read, Total);
    for (i = 0; i < Read; i++)
    {
        if (!_wcsicmp(Info[i].shi0_netname, Name))
            Found = TRUE;
    }
    NetApiBufferFree(Info);
    return Found;
}

static void
TestSpecialShares(void)
{
    PSHARE_INFO_2 Info2 = NULL;
    PSHARE_INFO_1 Info1 = NULL;
    WCHAR WinDir[MAX_PATH];
    NET_API_STATUS Status;

    ok(FindShare0(L"IPC$"), "IPC$ not listed\n");
    ok(FindShare0(L"ADMIN$"), "ADMIN$ not listed\n");

    Status = NetShareGetInfo(NULL, L"IPC$", 1, (LPBYTE *)&Info1);
    ok(Status == NERR_Success, "NetShareGetInfo(IPC$) returned %lu\n", Status);
    if (Status == NERR_Success)
    {
        ok(Info1->shi1_type == (STYPE_IPC | STYPE_SPECIAL), "IPC$ type 0x%lx\n", Info1->shi1_type);
        ok(!_wcsicmp(Info1->shi1_netname, L"IPC$"), "name %S\n", Info1->shi1_netname);
        NetApiBufferFree(Info1);
    }

    Status = NetShareGetInfo(NULL, L"ADMIN$", 2, (LPBYTE *)&Info2);
    ok(Status == NERR_Success, "NetShareGetInfo(ADMIN$) returned %lu\n", Status);
    if (Status == NERR_Success)
    {
        GetWindowsDirectoryW(WinDir, ARRAYSIZE(WinDir));
        ok(Info2->shi2_type == (STYPE_DISKTREE | STYPE_SPECIAL), "ADMIN$ type 0x%lx\n", Info2->shi2_type);
        ok(Info2->shi2_path && !_wcsicmp(Info2->shi2_path, WinDir),
           "ADMIN$ path %S, expected %S\n", Info2->shi2_path, WinDir);
        NetApiBufferFree(Info2);
    }

    Status = NetShareGetInfo(NULL, L"no_such_share_zz", 1, (LPBYTE *)&Info1);
    ok(Status == NERR_NetNameNotFound, "NetShareGetInfo(missing) returned %lu\n", Status);
}

static void
TestAddDel(void)
{
    WCHAR Dir[MAX_PATH], Missing[MAX_PATH];
    SHARE_INFO_2 Add;
    PSHARE_INFO_2 Info2 = NULL;
    DWORD ParmErr = 0;
    NET_API_STATUS Status;

    GetTempPathW(ARRAYSIZE(Dir), Dir);
    wcscat(Dir, L"rostest_share_dir");
    CreateDirectoryW(Dir, NULL);
    GetTempPathW(ARRAYSIZE(Missing), Missing);
    wcscat(Missing, L"rostest_share_missing_zz");

    /* leftovers from an aborted run */
    NetShareDel(NULL, (LPWSTR)TestShare, 0);

    ZeroMemory(&Add, sizeof(Add));
    Add.shi2_netname = (LPWSTR)TestShare;
    Add.shi2_type = STYPE_DISKTREE;
    Add.shi2_remark = L"rostest remark";
    Add.shi2_max_uses = (DWORD)-1;
    Add.shi2_path = Missing;
    Status = NetShareAdd(NULL, 2, (LPBYTE)&Add, &ParmErr);
    ok(Status == NERR_UnknownDevDir, "NetShareAdd(missing dir) returned %lu\n", Status);

    Status = NetShareAdd(NULL, 1, (LPBYTE)&Add, &ParmErr);
    ok(Status == ERROR_INVALID_LEVEL, "NetShareAdd(level 1) returned %lu\n", Status);

    Add.shi2_path = Dir;
    Status = NetShareAdd(NULL, 2, (LPBYTE)&Add, &ParmErr);
    ok(Status == NERR_Success, "NetShareAdd returned %lu (parm %lu)\n", Status, ParmErr);
    if (Status != NERR_Success)
        goto done;

    Status = NetShareAdd(NULL, 2, (LPBYTE)&Add, &ParmErr);
    ok(Status == NERR_DuplicateShare, "second NetShareAdd returned %lu\n", Status);

    ok(FindShare0(TestShare), "added share not enumerated\n");

    Status = NetShareGetInfo(NULL, (LPWSTR)TestShare, 2, (LPBYTE *)&Info2);
    ok(Status == NERR_Success, "NetShareGetInfo returned %lu\n", Status);
    if (Status == NERR_Success)
    {
        ok(Info2->shi2_type == STYPE_DISKTREE, "type 0x%lx\n", Info2->shi2_type);
        ok(Info2->shi2_path && !_wcsicmp(Info2->shi2_path, Dir), "path %S\n", Info2->shi2_path);
        ok(Info2->shi2_remark && !wcscmp(Info2->shi2_remark, L"rostest remark"),
           "remark %S\n", Info2->shi2_remark);
        NetApiBufferFree(Info2);
    }

    Status = NetShareDel(NULL, (LPWSTR)TestShare, 0);
    ok(Status == NERR_Success, "NetShareDel returned %lu\n", Status);
    ok(!FindShare0(TestShare), "deleted share still enumerated\n");

    Status = NetShareDel(NULL, (LPWSTR)TestShare, 0);
    ok(Status == NERR_NetNameNotFound, "second NetShareDel returned %lu\n", Status);

done:
    RemoveDirectoryW(Dir);
}

START_TEST(NetShare)
{
    TestSpecialShares();
    TestAddDel();
}
