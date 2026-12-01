/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the options the TCP/IP helper keeps: how large they are,
 *              that getsockopt() answers the IPPROTO_IP ones, and that a
 *              socket WSADuplicateSocket() makes has them
 */

#include "ws2_32.h"

/* A listener on the loopback, and the address it listens on */
static
SOCKET
Listen(
    _Out_ struct sockaddr_in *Address)
{
    SOCKET Listener;
    int Length = sizeof(*Address);
    int Result;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Listener == INVALID_SOCKET)
        return INVALID_SOCKET;

    ZeroMemory(Address, sizeof(*Address));
    Address->sin_family = AF_INET;
    Address->sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Listener, (struct sockaddr *)Address, sizeof(*Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Result = getsockname(Listener, (struct sockaddr *)Address, &Length);
    ok(Result == 0, "getsockname failed with %d\n", WSAGetLastError());
    Result = listen(Listener, 1);
    ok(Result == 0, "listen failed with %d\n", WSAGetLastError());

    return Listener;
}

/* The value of an option, the length getsockopt() answers it in, and
 * whether it succeeded */
static
int
GetOption(
    _In_ SOCKET Socket,
    _In_ int Level,
    _In_ int Name,
    _Out_ DWORD *Value,
    _Inout_ int *Length)
{
    *Value = 0xDEADBEEF;
    return getsockopt(Socket, Level, Name, (char *)Value, Length);
}

static
int
SetOption(
    _In_ SOCKET Socket,
    _In_ int Level,
    _In_ int Name,
    _In_ DWORD Value,
    _In_ int Length)
{
    return setsockopt(Socket, Level, Name, (const char *)&Value, Length);
}

/* SO_KEEPALIVE and SO_DONTROUTE are a BOOLEAN, as Wine's test_optsize()
 * finds on Windows: the first byte of what they are set to, of any length
 * but 0, and one byte to get */
static
VOID
TestOneByte(
    _In_ PCSTR Name,
    _In_ int Level,
    _In_ int Option)
{
    SOCKET Socket;
    UINT64 Value64;
    DWORD Value;
    int Length, Result;

    Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;

    Length = sizeof(Value);
    Result = GetOption(Socket, Level, Option, &Value, &Length);
    ok(Result == 0, "%s: getsockopt failed with %d\n", Name, WSAGetLastError());
    ok(Length == 1, "%s: the option is %d bytes\n", Name, Length);
    ok(Value == 0xDEADBE00, "%s: got %#lx on a new socket\n", Name, Value);

    Result = SetOption(Socket, Level, Option, 1, 1);
    ok(Result == 0, "%s: setsockopt of 1 byte failed with %d\n", Name, WSAGetLastError());
    Length = sizeof(Value);
    Result = GetOption(Socket, Level, Option, &Value, &Length);
    ok(Result == 0, "%s: getsockopt failed with %d\n", Name, WSAGetLastError());
    ok(Length == 1, "%s: the option is %d bytes\n", Name, Length);
    ok(Value == 0xDEADBE01, "%s: got %#lx\n", Name, Value);

    /* The first byte of a DWORD 0x100 is 0 */
    Result = SetOption(Socket, Level, Option, 0x100, sizeof(DWORD));
    ok(Result == 0, "%s: setsockopt failed with %d\n", Name, WSAGetLastError());
    Length = sizeof(Value);
    Result = GetOption(Socket, Level, Option, &Value, &Length);
    ok(Result == 0, "%s: getsockopt failed with %d\n", Name, WSAGetLastError());
    ok(Length == 1, "%s: the option is %d bytes\n", Name, Length);
    ok(Value == 0xDEADBE00, "%s: got %#lx after a set to 0x100\n", Name, Value);

    Result = SetOption(Socket, Level, Option, 1, 2);
    ok(Result == 0, "%s: setsockopt of 2 bytes failed with %d\n", Name, WSAGetLastError());
    Length = 2;
    Result = GetOption(Socket, Level, Option, &Value, &Length);
    ok(Result == 0, "%s: getsockopt failed with %d\n", Name, WSAGetLastError());
    ok(Length == 1, "%s: the option is %d bytes\n", Name, Length);
    ok(Value == 0xDEADBE01, "%s: got %#lx\n", Name, Value);

    Value64 = 0xFFFFFFFF00000001ULL;
    Result = setsockopt(Socket, Level, Option, (const char *)&Value64, sizeof(Value64));
    ok(Result == 0, "%s: setsockopt of 8 bytes failed with %d\n", Name, WSAGetLastError());
    Value64 = 0;
    Length = sizeof(Value64);
    Result = getsockopt(Socket, Level, Option, (char *)&Value64, &Length);
    ok(Result == 0, "%s: getsockopt failed with %d\n", Name, WSAGetLastError());
    ok(Length == 1, "%s: the option is %d bytes\n", Name, Length);
    ok(Value64 == 1, "%s: got %#I64x\n", Name, Value64);

    Result = SetOption(Socket, Level, Option, 1, 0);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT,
       "%s: setsockopt of 0 bytes returned %d, error %d\n", Name, Result, WSAGetLastError());
    Length = 0;
    Result = GetOption(Socket, Level, Option, &Value, &Length);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT,
       "%s: getsockopt into 0 bytes returned %d, error %d\n", Name, Result, WSAGetLastError());

    closesocket(Socket);
}

/* The IPPROTO_IP options getsockopt() answers: IP_TTL, IP_DONTFRAGMENT,
 * and IP_HDRINCL, which only a raw socket has */
static
VOID
CheckDword(
    _In_ PCSTR Kind,
    _In_ SOCKET Socket,
    _In_ int Option,
    _In_ DWORD Expected)
{
    DWORD Value;
    int Length = sizeof(Value);
    int Result;

    Result = GetOption(Socket, IPPROTO_IP, Option, &Value, &Length);
    ok(Result == 0, "%s, option %d: getsockopt failed with %d\n", Kind, Option, WSAGetLastError());
    ok(Length == sizeof(DWORD), "%s, option %d: the option is %d bytes\n", Kind, Option, Length);
    ok(Value == Expected, "%s, option %d: got %lu, expected %lu\n", Kind, Option, Value, Expected);
}

/* IP_TTL takes a byte, as Wine's test_optsize() finds on Windows: a DWORD
 * of 4 bytes or more, the first byte of anything shorter but 0, and gets
 * as a DWORD into 4 bytes or more, as a byte into less */
static
VOID
TestTtl(void)
{
    SOCKET Socket;
    DWORD Value;
    int Length, Result;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;

    CheckDword("new", Socket, IP_TTL, 128);

    Result = SetOption(Socket, IPPROTO_IP, IP_TTL, 33, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
    CheckDword("set", Socket, IP_TTL, 33);

    Length = 1;
    Result = GetOption(Socket, IPPROTO_IP, IP_TTL, &Value, &Length);
    ok(Result == 0, "getsockopt(IP_TTL) into 1 byte failed with %d\n", WSAGetLastError());
    ok(Length == 1, "The option is %d bytes\n", Length);
    ok(Value == 0xDEADBE21, "Got %#lx\n", Value);

    Result = SetOption(Socket, IPPROTO_IP, IP_TTL, 0xFFFFFF22, 1);
    ok(Result == 0, "setsockopt(IP_TTL) of 1 byte failed with %d\n", WSAGetLastError());
    CheckDword("1 byte", Socket, IP_TTL, 0x22);

    Result = SetOption(Socket, IPPROTO_IP, IP_TTL, 0x100, sizeof(DWORD));
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
       "setsockopt(IP_TTL) to 0x100 returned %d, error %d\n", Result, WSAGetLastError());
    CheckDword("refused", Socket, IP_TTL, 0x22);

    Result = SetOption(Socket, IPPROTO_IP, IP_TTL, 1, 0);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT,
       "setsockopt(IP_TTL) of 0 bytes returned %d, error %d\n", Result, WSAGetLastError());
    Length = 0;
    Result = GetOption(Socket, IPPROTO_IP, IP_TTL, &Value, &Length);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEFAULT,
       "getsockopt(IP_TTL) into 0 bytes returned %d, error %d\n", Result, WSAGetLastError());

    closesocket(Socket);
}

/* IP_DONTFRAGMENT is a BOOL (Wine's test_set_getsockopt()) */
static
VOID
TestDontFragment(
    _In_ int Type)
{
    SOCKET Socket;
    int Result;

    Socket = socket(AF_INET, Type, 0);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;

    CheckDword("new", Socket, IP_DONTFRAGMENT, 0);
    Result = SetOption(Socket, IPPROTO_IP, IP_DONTFRAGMENT, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    CheckDword("set", Socket, IP_DONTFRAGMENT, 1);
    Result = SetOption(Socket, IPPROTO_IP, IP_DONTFRAGMENT, 0xDEAD, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    CheckDword("0xdead", Socket, IP_DONTFRAGMENT, 1);
    Result = SetOption(Socket, IPPROTO_IP, IP_DONTFRAGMENT, 0, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    CheckDword("cleared", Socket, IP_DONTFRAGMENT, 0);

    closesocket(Socket);
}

/* IP_HDRINCL is a raw socket's: Windows since Vista refuses it on any other
 * (Wine's test_set_getsockopt()) */
static
VOID
TestHeaderInclude(void)
{
    SOCKET Socket;
    DWORD Value;
    int Length, Result;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket != INVALID_SOCKET)
    {
        Result = SetOption(Socket, IPPROTO_IP, IP_HDRINCL, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "setsockopt(IP_HDRINCL) on UDP returned %d, error %d\n", Result, WSAGetLastError());
        Length = sizeof(Value);
        Result = GetOption(Socket, IPPROTO_IP, IP_HDRINCL, &Value, &Length);
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "getsockopt(IP_HDRINCL) on UDP returned %d, error %d\n", Result, WSAGetLastError());
        ok(Value == 0xDEADBEEF, "Got %#lx\n", Value);
        closesocket(Socket);
    }

    Socket = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (Socket == INVALID_SOCKET)
    {
        skip("No raw socket: %d\n", WSAGetLastError());
        return;
    }
    CheckDword("raw", Socket, IP_HDRINCL, 0);
    Result = SetOption(Socket, IPPROTO_IP, IP_HDRINCL, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_HDRINCL) failed with %d\n", WSAGetLastError());
    CheckDword("raw, set", Socket, IP_HDRINCL, 1);
    Result = SetOption(Socket, IPPROTO_IP, IP_HDRINCL, 0, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_HDRINCL) failed with %d\n", WSAGetLastError());
    CheckDword("raw, cleared", Socket, IP_HDRINCL, 0);
    closesocket(Socket);
}

/* The TTL of a TCP socket, whatever it has of its TDI objects, and of the
 * socket a listener accepts */
static
VOID
TestStreamTtl(void)
{
    SOCKET Listener, Client, Accepted;
    struct sockaddr_in Address, Local;
    int Result;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Listener != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Listener == INVALID_SOCKET)
        return;
    Result = SetOption(Listener, IPPROTO_IP, IP_TTL, 66, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
    CheckDword("listener, unbound", Listener, IP_TTL, 66);
    closesocket(Listener);

    Listener = Listen(&Address);
    if (Listener == INVALID_SOCKET)
        return;
    Result = SetOption(Listener, IPPROTO_IP, IP_TTL, 66, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
    CheckDword("listener", Listener, IP_TTL, 66);

    Client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Client != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    Result = SetOption(Client, IPPROTO_IP, IP_TTL, 44, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
    ZeroMemory(&Local, sizeof(Local));
    Local.sin_family = AF_INET;
    Local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Client, (struct sockaddr *)&Local, sizeof(Local));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    CheckDword("client, bound", Client, IP_TTL, 44);
    Result = connect(Client, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "connect failed with %d\n", WSAGetLastError());
    CheckDword("client, connected", Client, IP_TTL, 44);
    Result = SetOption(Client, IPPROTO_IP, IP_TTL, 45, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
    CheckDword("client, set connected", Client, IP_TTL, 45);

    Accepted = accept(Listener, NULL, NULL);
    ok(Accepted != INVALID_SOCKET, "accept failed with %d\n", WSAGetLastError());
    if (Accepted != INVALID_SOCKET)
    {
        CheckDword("accepted", Accepted, IP_TTL, 66);
        Result = SetOption(Accepted, IPPROTO_IP, IP_TTL, 99, sizeof(DWORD));
        ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());
        CheckDword("accepted, set", Accepted, IP_TTL, 99);
        CheckDword("listener, after", Listener, IP_TTL, 66);
        closesocket(Accepted);
    }

    closesocket(Client);
    closesocket(Listener);
}

/* A socket WSADuplicateSocket() makes is the same socket: it has the
 * options the helper keeps */
static
VOID
TestDuplicate(
    _In_ BOOL Connected)
{
    SOCKET Listener = INVALID_SOCKET, Socket, Duplicate, Accepted;
    struct sockaddr_in Address;
    WSAPROTOCOL_INFOW Info;
    DWORD Value;
    int Length, Result;

    if (Connected)
    {
        Listener = Listen(&Address);
        if (Listener == INVALID_SOCKET)
            return;
    }

    Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        goto Close;
    if (Connected)
    {
        Result = connect(Socket, (struct sockaddr *)&Address, sizeof(Address));
        ok(Result == 0, "connect failed with %d\n", WSAGetLastError());
    }
    Result = SetOption(Socket, IPPROTO_TCP, TCP_NODELAY, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
    Result = SetOption(Socket, SOL_SOCKET, SO_KEEPALIVE, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(SO_KEEPALIVE) failed with %d\n", WSAGetLastError());
    Result = SetOption(Socket, IPPROTO_IP, IP_TTL, 77, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_TTL) failed with %d\n", WSAGetLastError());

    Result = WSADuplicateSocketW(Socket, GetCurrentProcessId(), &Info);
    ok(Result == 0, "WSADuplicateSocketW failed with %d\n", WSAGetLastError());
    Duplicate = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &Info, 0, 0);
    ok(Duplicate != INVALID_SOCKET, "WSASocketW failed with %d\n", WSAGetLastError());
    if (Duplicate != INVALID_SOCKET)
    {
        Length = sizeof(Value);
        Result = GetOption(Duplicate, IPPROTO_TCP, TCP_NODELAY, &Value, &Length);
        ok(Result == 0, "getsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
        ok((Value & 0xFF) == 1, "Connected %d: TCP_NODELAY is %#lx\n", Connected, Value);
        Length = sizeof(Value);
        Result = GetOption(Duplicate, SOL_SOCKET, SO_KEEPALIVE, &Value, &Length);
        ok(Result == 0, "getsockopt(SO_KEEPALIVE) failed with %d\n", WSAGetLastError());
        ok((Value & 0xFF) == 1, "Connected %d: SO_KEEPALIVE is %#lx\n", Connected, Value);
        CheckDword(Connected ? "duplicate, connected" : "duplicate", Duplicate, IP_TTL, 77);

        /* What is set on it is its own */
        Result = SetOption(Duplicate, IPPROTO_TCP, TCP_NODELAY, 0, sizeof(DWORD));
        ok(Result == 0, "setsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
        Length = sizeof(Value);
        Result = GetOption(Socket, IPPROTO_TCP, TCP_NODELAY, &Value, &Length);
        ok(Result == 0, "getsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
        ok((Value & 0xFF) == 1, "Connected %d: the original's TCP_NODELAY is %#lx\n", Connected, Value);

        closesocket(Duplicate);
    }
    closesocket(Socket);

Close:
    if (Listener != INVALID_SOCKET)
    {
        if (Connected)
        {
            Accepted = accept(Listener, NULL, NULL);
            if (Accepted != INVALID_SOCKET)
                closesocket(Accepted);
        }
        closesocket(Listener);
    }
}

START_TEST(sockopt)
{
    WSADATA WsaData;
    int Result;

    Result = WSAStartup(MAKEWORD(2, 2), &WsaData);
    ok(Result == 0, "WSAStartup failed with %d\n", Result);
    if (Result)
        return;

    TestOneByte("SO_KEEPALIVE", SOL_SOCKET, SO_KEEPALIVE);
    TestOneByte("SO_DONTROUTE", SOL_SOCKET, SO_DONTROUTE);
    TestTtl();
    TestDontFragment(SOCK_DGRAM);
    TestDontFragment(SOCK_STREAM);
    TestHeaderInclude();
    TestStreamTtl();
    TestDuplicate(FALSE);
    TestDuplicate(TRUE);

    WSACleanup();
}
