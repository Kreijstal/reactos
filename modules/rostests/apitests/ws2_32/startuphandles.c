/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that WSACleanup closes the handles that WSAStartup opened
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"

#define ROUNDS 50

static
VOID
OnlyStartup(VOID)
{
    WSADATA WsaData;

    WSAStartup(MAKEWORD(2, 2), &WsaData);
    WSACleanup();
}

static
VOID
StartupAndSocket(VOID)
{
    WSADATA WsaData;
    SOCKET Socket;

    WSAStartup(MAKEWORD(2, 2), &WsaData);
    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    closesocket(Socket);
    WSACleanup();
}

static
VOID
StartupAndLookup(VOID)
{
    WSADATA WsaData;

    WSAStartup(MAKEWORD(2, 2), &WsaData);
    gethostbyname("127.0.0.1");
    WSACleanup();
}

/* Works without WSAStartup */
static
VOID
AddressToString(VOID)
{
    struct in_addr Address;

    Address.s_addr = htonl(INADDR_LOOPBACK);
    inet_ntoa(Address);
}

static
VOID
TestHandles(PCSTR Name, VOID (*Function)(VOID))
{
    DWORD Before = 0, After = 0;
    ULONG i;

    /* The first calls load DLLs and create what stays */
    Function();
    Function();

    ok(GetProcessHandleCount(GetCurrentProcess(), &Before), "GetProcessHandleCount failed\n");
    for (i = 0; i < ROUNDS; i++)
        Function();
    ok(GetProcessHandleCount(GetCurrentProcess(), &After), "GetProcessHandleCount failed\n");

    /* Other threads of the process may open a few */
    ok(After < Before + ROUNDS / 2, "%s: %lu handles before and %lu after %u rounds\n", Name, Before, After, ROUNDS);
}

START_TEST(startuphandles)
{
    TestHandles("inet_ntoa", AddressToString);
    TestHandles("WSAStartup", OnlyStartup);
    TestHandles("socket", StartupAndSocket);
    TestHandles("gethostbyname", StartupAndLookup);
}
