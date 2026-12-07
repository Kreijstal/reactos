/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later
 * PURPOSE:     Unicode host name and buffer size semantics.
 */

#include "ws2_32.h"

START_TEST(GetHostNameW)
{
    INT (WSAAPI *pGetHostNameW)(PWSTR, INT);
    WSADATA Data;
    WCHAR Name[256], Expected[256];
    INT Result, Length;

    pGetHostNameW = (void *)GetProcAddress(GetModuleHandleW(L"ws2_32.dll"), "GetHostNameW");
    if (!pGetHostNameW)
    {
        skip("GetHostNameW requires Windows 8 or later\n");
        return;
    }
    Result = WSAStartup(MAKEWORD(2, 2), &Data);
    ok_int(Result, 0);
    if (Result)
        return;

    WSASetLastError(0xdeadbeef);
    ok_int(pGetHostNameW(NULL, 256), SOCKET_ERROR);
    ok_int(WSAGetLastError(), WSAEFAULT);

    Result = pGetHostNameW(Expected, _countof(Expected));
    ok_int(Result, 0);
    if (!Result)
    {
        Length = wcslen(Expected);
        ok(Length != 0, "Empty host name\n");
        wcscpy(Name, L"sentinel");
        WSASetLastError(0xdeadbeef);
        ok_int(pGetHostNameW(Name, Length), SOCKET_ERROR);
        ok_int(WSAGetLastError(), WSAEFAULT);
        ok(!wcscmp(Name, L"sentinel"), "Short buffer modified\n");
        ok_int(pGetHostNameW(Name, Length + 1), 0);
        ok(!wcscmp(Name, Expected), "Host name changed\n");
        wcscpy(Name, L"sentinel");
        ok_int(pGetHostNameW(Name, 0), SOCKET_ERROR);
        ok_int(WSAGetLastError(), WSAEFAULT);
        ok(!wcscmp(Name, L"sentinel"), "Zero-sized buffer modified\n");
        ok_int(pGetHostNameW(Name, -1), SOCKET_ERROR);
        ok_int(WSAGetLastError(), WSAEFAULT);
    }
    WSACleanup();
}
