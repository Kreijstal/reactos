/*
 * PROJECT:     ReactOS Winsock API tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Exercise the AF_UNIX protocol mapping and TDI address lengths
 */
#include "ws2_32.h"
#include <afunix.h>

C_ASSERT(sizeof(SOCKADDR_UN) == 110);

START_TEST(afunix)
{
    WSADATA Data;
    SOCKADDR_UN Address = { AF_UNIX, { 0 } };
    WSAPROTOCOL_INFOW Protocol;
    SOCKET Local;
    int Result, Length;

    Result = WSAStartup(MAKEWORD(2, 2), &Data);
    ok(Result == 0, "WSAStartup returned %d\n", Result);
    if (Result)
        return;

    Local = socket(AF_UNIX, SOCK_STREAM, 0);
    if (Local == INVALID_SOCKET)
    {
        skip("No AF_UNIX stream provider, error %d\n", WSAGetLastError());
        WSACleanup();
        return;
    }

    Length = sizeof(Protocol);
    Result = getsockopt(Local, SOL_SOCKET, SO_PROTOCOL_INFOW, (char *)&Protocol, &Length);
    ok(!Result, "SO_PROTOCOL_INFOW failed with %d\n", WSAGetLastError());
    if (!Result)
    {
        ok(Protocol.iAddressFamily == AF_UNIX, "family %d\n", Protocol.iAddressFamily);
        ok(Protocol.iProtocol == 0, "protocol %d\n", Protocol.iProtocol);
        ok(Protocol.iMaxSockAddr == sizeof(Address), "max address %d\n", Protocol.iMaxSockAddr);
    }

    /* Binding just the family needs no filesystem support. */
    Result = bind(Local, (struct sockaddr *)&Address, FIELD_OFFSET(SOCKADDR_UN, sun_path));
    ok(!Result, "unnamed bind failed with %d\n", WSAGetLastError());
    if (!Result)
    {
        memset(&Address, 0x55, sizeof(Address));
        Length = sizeof(Address);
        Result = getsockname(Local, (struct sockaddr *)&Address, &Length);
        ok(!Result, "getsockname failed with %d\n", WSAGetLastError());
        if (!Result)
        {
            ok(Address.sun_family == AF_UNIX, "family %u\n", Address.sun_family);
            ok(Length >= 2 && Length <= sizeof(Address), "length %d\n", Length);
            ok(Length == 2 || !Address.sun_path[0], "expected an unnamed endpoint\n");
        }
    }

    closesocket(Local);
    WSACleanup();
}
