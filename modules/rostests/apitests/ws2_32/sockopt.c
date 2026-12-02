/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test the options the TCP/IP helper keeps: how large they are,
 *              that getsockopt() answers the IPPROTO_IP ones, and that a
 *              socket WSADuplicateSocket() makes has them; the options and
 *              levels it does not have, keep-alive among them on a socket
 *              that is not a stream socket; what IP_HDRINCL and
 *              IP_DONTFRAGMENT do to what is sent and received; and what a
 *              raw socket of a protocol without a transport receives
 */

#include "ws2_32.h"
#include <mstcpip.h>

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

/* IP_DONTFRAGMENT is a BOOL (Wine's test_set_getsockopt()).  A new stream
 * socket has it set, TCP doing path MTU discovery, any other not (verified
 * on Windows 8.1). */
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

    CheckDword(Type == SOCK_STREAM ? "new stream" : "new", Socket, IP_DONTFRAGMENT,
               Type == SOCK_STREAM);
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

        /* What is set on it is the socket's: Windows 8.1 then answers the
         * new value on the original too, connected or not */
        Result = SetOption(Duplicate, IPPROTO_TCP, TCP_NODELAY, 0, sizeof(DWORD));
        ok(Result == 0, "setsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
        Length = sizeof(Value);
        Result = GetOption(Socket, IPPROTO_TCP, TCP_NODELAY, &Value, &Length);
        ok(Result == 0, "getsockopt(TCP_NODELAY) failed with %d\n", WSAGetLastError());
        todo_ros ok((Value & 0xFF) == 0, "Connected %d: the original's TCP_NODELAY is %#lx\n", Connected, Value);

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

/* An option of a level the helper does not have is WSAEINVAL (Wine's
 * test_set_getsockopt()), an option it does not have of one of its levels
 * WSAENOPROTOOPT */
static
VOID
TestUnknown(void)
{
    SOCKET Socket;
    DWORD Value;
    int Length, Result;

    Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket != INVALID_SOCKET)
    {
        Result = SetOption(Socket, 0x8000, IP_TTL, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "setsockopt of level 0x8000 returned %d, error %d\n", Result, WSAGetLastError());
        Length = sizeof(Value);
        Result = GetOption(Socket, 0x8000, IP_TTL, &Value, &Length);
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "getsockopt of level 0x8000 returned %d, error %d\n", Result, WSAGetLastError());

        Result = SetOption(Socket, IPPROTO_IP, 0x6FFF, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAENOPROTOOPT,
           "setsockopt of IPPROTO_IP option 0x6fff returned %d, error %d\n", Result, WSAGetLastError());
        Result = SetOption(Socket, IPPROTO_TCP, 0x6FFF, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAENOPROTOOPT,
           "setsockopt of IPPROTO_TCP option 0x6fff returned %d, error %d\n", Result, WSAGetLastError());

        /* The TTL is what it was */
        CheckDword("unknown options", Socket, IP_TTL, 128);
        closesocket(Socket);
    }

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket != INVALID_SOCKET)
    {
        Result = SetOption(Socket, 0xFFFFFFFF, IP_TTL, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "setsockopt of level 0xffffffff returned %d, error %d\n", Result, WSAGetLastError());
        /* Unlike the other levels' (verified on Windows 8.1) */
        Result = SetOption(Socket, IPPROTO_UDP, 0x6FFF, 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "setsockopt of IPPROTO_UDP option 0x6fff returned %d, error %d\n", Result, WSAGetLastError());
        closesocket(Socket);
    }
}

/* The IPPROTO_TCP level is a TCP socket's: on a socket of another type
 * setsockopt() and getsockopt() answer WSAEINVAL (verified on Windows 8.1) */
static
VOID
TestTcpLevel(
    _In_ int Type,
    _In_ int Protocol)
{
    static const int Options[] = { TCP_NODELAY, TCP_MAXSEG, TCP_KEEPALIVE, 0x6FFF };
    SOCKET Socket;
    DWORD Value;
    int Length, Result;
    ULONG i;

    Socket = socket(AF_INET, Type, Protocol);
    if (Socket == INVALID_SOCKET)
    {
        skip("socket(%d, %d) failed with %d\n", Type, Protocol, WSAGetLastError());
        return;
    }

    for (i = 0; i < _countof(Options); i++)
    {
        Result = SetOption(Socket, IPPROTO_TCP, Options[i], 1, sizeof(DWORD));
        ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
           "Type %d: setsockopt of IPPROTO_TCP option %#x returned %d, error %d\n",
           Type, Options[i], Result, WSAGetLastError());
    }

    Length = sizeof(Value);
    Result = GetOption(Socket, IPPROTO_TCP, TCP_NODELAY, &Value, &Length);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
       "Type %d: getsockopt(TCP_NODELAY) returned %d, error %d\n", Type, Result, WSAGetLastError());

    closesocket(Socket);
}

/* IP_MULTICAST_TTL and IP_MULTICAST_LOOP take a byte as IP_TTL does (Wine's
 * test_set_getsockopt() and test_optsize()); a new socket sends multicast
 * with a time to live of 1, and loops it back */
static
VOID
TestMulticast(void)
{
    SOCKET Socket;
    DWORD Value;
    int Length, Result;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;

    CheckDword("new", Socket, IP_MULTICAST_TTL, 1);
    CheckDword("new", Socket, IP_MULTICAST_LOOP, 1);

    Result = SetOption(Socket, IPPROTO_IP, IP_MULTICAST_TTL, 5, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_MULTICAST_TTL) failed with %d\n", WSAGetLastError());
    CheckDword("set", Socket, IP_MULTICAST_TTL, 5);
    Result = SetOption(Socket, IPPROTO_IP, IP_MULTICAST_TTL, 0xFFFFFF07, 1);
    ok(Result == 0, "setsockopt(IP_MULTICAST_TTL) of 1 byte failed with %d\n", WSAGetLastError());
    CheckDword("1 byte", Socket, IP_MULTICAST_TTL, 7);
    Length = 1;
    Result = GetOption(Socket, IPPROTO_IP, IP_MULTICAST_TTL, &Value, &Length);
    ok(Result == 0, "getsockopt(IP_MULTICAST_TTL) into 1 byte failed with %d\n", WSAGetLastError());
    ok(Length == 1, "The option is %d bytes\n", Length);
    ok(Value == 0xDEADBE07, "Got %#lx\n", Value);

    /* The unicast one is its own */
    CheckDword("multicast set", Socket, IP_TTL, 128);

    Result = SetOption(Socket, IPPROTO_IP, IP_MULTICAST_LOOP, 0, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_MULTICAST_LOOP) failed with %d\n", WSAGetLastError());
    CheckDword("cleared", Socket, IP_MULTICAST_LOOP, 0);
    Result = SetOption(Socket, IPPROTO_IP, IP_MULTICAST_LOOP, 1, 1);
    ok(Result == 0, "setsockopt(IP_MULTICAST_LOOP) of 1 byte failed with %d\n", WSAGetLastError());
    CheckDword("set", Socket, IP_MULTICAST_LOOP, 1);

    closesocket(Socket);
}

/* The Internet checksum of Length bytes of Data */
static
USHORT
Checksum(
    _In_reads_bytes_(Length) const void *Data,
    _In_ int Length)
{
    const UCHAR *Bytes = Data;
    ULONG Sum = 0;
    int i;

    for (i = 0; i + 1 < Length; i += 2)
        Sum += (Bytes[i] << 8) | Bytes[i + 1];
    if (i < Length)
        Sum += Bytes[i] << 8;
    while (Sum >> 16)
        Sum = (Sum & 0xFFFF) + (Sum >> 16);

    return htons((USHORT)~Sum);
}

#define ECHO_DATA "IP_HDRINCL"

/* An ICMP echo reply of Sequence, which nothing on the loopback answers */
static
int
MakeIcmp(
    _Out_writes_bytes_(32) UCHAR *Icmp,
    _In_ USHORT Sequence)
{
    int Length = 8 + sizeof(ECHO_DATA);

    ZeroMemory(Icmp, Length);
    *(USHORT *)&Icmp[4] = htons((USHORT)GetCurrentProcessId());
    *(USHORT *)&Icmp[6] = htons(Sequence);
    memcpy(&Icmp[8], ECHO_DATA, sizeof(ECHO_DATA));
    *(USHORT *)&Icmp[2] = Checksum(Icmp, Length);

    return Length;
}

/* How much Receiver got of the datagram with the ICMP message of Sequence,
 * 0 if it got none */
static
int
ReceiveIcmp(
    _In_ SOCKET Receiver,
    _In_ USHORT Sequence,
    _Out_writes_bytes_(BufferLength) UCHAR *Buffer,
    _In_ int BufferLength)
{
    int Length, HeaderLength;

    for (;;)
    {
        Length = recv(Receiver, (char *)Buffer, BufferLength, 0);
        if (Length == SOCKET_ERROR)
        {
            ok(WSAGetLastError() == WSAETIMEDOUT, "recv failed with %d\n", WSAGetLastError());
            return 0;
        }

        /* The ICMP message, past the IP header if there is one */
        HeaderLength = ((Buffer[0] >> 4) == 4) ? (Buffer[0] & 0x0F) * 4 : 0;
        if (Length >= HeaderLength + 8 + (int)sizeof(ECHO_DATA) &&
            Buffer[HeaderLength] == 0 &&
            *(USHORT *)&Buffer[HeaderLength + 4] == htons((USHORT)GetCurrentProcessId()) &&
            *(USHORT *)&Buffer[HeaderLength + 6] == htons(Sequence))
        {
            return Length;
        }
    }
}

/* A raw socket receives the IP header with the data, whatever IP_HDRINCL
 * says.  With IP_HDRINCL what it sends is the IP header the caller gives
 * and the data; the stack fills in the total length and the checksum, and
 * the identification and source address the caller left zero. */
static
VOID
TestHeaderIncludeData(void)
{
    SOCKET Sender, Receiver;
    struct sockaddr_in Address;
    UCHAR Datagram[64], Buffer[256];
    DWORD Timeout = 3000;
    int IcmpLength, Length, Result;

    Receiver = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (Receiver == INVALID_SOCKET)
    {
        skip("No raw socket: %d\n", WSAGetLastError());
        return;
    }
    Sender = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    ok(Sender != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Receiver, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Result = setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    ok(Result == 0, "setsockopt(SO_RCVTIMEO) failed with %d\n", WSAGetLastError());

    /* The header comes with the data */
    IcmpLength = MakeIcmp(Datagram, 1);
    Result = sendto(Sender, (const char *)Datagram, IcmpLength, 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == IcmpLength, "sendto returned %d, error %d\n", Result, WSAGetLastError());
    Length = ReceiveIcmp(Receiver, 1, Buffer, sizeof(Buffer));
    ok(Length == 20 + IcmpLength, "Received %d bytes, expected %d\n", Length, 20 + IcmpLength);
    ok(Buffer[0] == 0x45 && Buffer[9] == IPPROTO_ICMP, "No IP header: %02x %02x\n", Buffer[0], Buffer[9]);
    ok(Buffer[8] == 128, "Sent with a TTL of %u\n", Buffer[8]);

    /* IP_HDRINCL off: it still does */
    Result = SetOption(Receiver, IPPROTO_IP, IP_HDRINCL, 0, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_HDRINCL) failed with %d\n", WSAGetLastError());
    IcmpLength = MakeIcmp(Datagram, 2);
    Result = sendto(Sender, (const char *)Datagram, IcmpLength, 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == IcmpLength, "sendto returned %d, error %d\n", Result, WSAGetLastError());
    Length = ReceiveIcmp(Receiver, 2, Buffer, sizeof(Buffer));
    ok(Length == 20 + IcmpLength, "IP_HDRINCL off: received %d bytes, expected %d\n", Length, 20 + IcmpLength);
    ok(Buffer[0] == 0x45 && Buffer[9] == IPPROTO_ICMP, "IP_HDRINCL off: no IP header: %02x %02x\n", Buffer[0], Buffer[9]);

    /* The sender gives the header */
    Result = SetOption(Sender, IPPROTO_IP, IP_HDRINCL, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_HDRINCL) failed with %d\n", WSAGetLastError());
    ZeroMemory(Datagram, 20);
    Datagram[0] = 0x45;
    Datagram[8] = 77;
    Datagram[9] = IPPROTO_ICMP;
    memcpy(&Datagram[16], &Address.sin_addr, 4);
    IcmpLength = MakeIcmp(&Datagram[20], 3);
    Result = sendto(Sender, (const char *)Datagram, 20 + IcmpLength, 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 20 + IcmpLength, "sendto returned %d, error %d\n", Result, WSAGetLastError());
    Length = ReceiveIcmp(Receiver, 3, Buffer, sizeof(Buffer));
    if (GetNTVersion() < _WIN32_WINNT_WIN10)
    {
        /* Windows 8.1 (verified) sends it (sendto succeeds), but no raw
         * socket on the loopback sees it, whether the header has the source
         * address or not */
        ok(Length == 0, "IP_HDRINCL: received %d bytes\n", Length);
    }
    else
    {
        /* Windows 10: unverified, it may not deliver it either; this is
         * what ReactOS does */
        ok(Length == 20 + IcmpLength, "IP_HDRINCL: received %d bytes, expected %d\n", Length, 20 + IcmpLength);
        ok(Buffer[8] == 77, "IP_HDRINCL: sent with a TTL of %u\n", Buffer[8]);
        ok(ntohs(*(USHORT *)&Buffer[2]) == 20 + IcmpLength, "IP_HDRINCL: total length %u\n", ntohs(*(USHORT *)&Buffer[2]));
        ok(*(ULONG *)&Buffer[12] == htonl(INADDR_LOOPBACK), "IP_HDRINCL: from %#lx\n", ntohl(*(ULONG *)&Buffer[12]));
    }

    closesocket(Sender);
    closesocket(Receiver);
}

/* A raw socket receives the datagrams of the protocol it was opened for,
 * whichever that is (TCP/IP raw sockets in the Windows docs): one the stack
 * has no transport of its own for goes to it, and not to a raw socket of
 * another protocol */
#define RAW_DATA "raw protocol"
static
VOID
TestRawProtocol(
    _In_ int Protocol)
{
    SOCKET Sender, Receiver, Other;
    struct sockaddr_in Address;
    UCHAR Buffer[256];
    DWORD Timeout = 3000;
    int Length, Result;

    Receiver = socket(AF_INET, SOCK_RAW, Protocol);
    if (Receiver == INVALID_SOCKET)
    {
        /* Whoever may open a raw socket may open one of any protocol */
        Result = WSAGetLastError();
        Other = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
        if (Other == INVALID_SOCKET)
        {
            skip("No raw socket: %d\n", WSAGetLastError());
            return;
        }
        ok(FALSE, "socket of protocol %d failed with %d\n", Protocol, Result);
        closesocket(Other);
        return;
    }
    Other = socket(AF_INET, SOCK_RAW, Protocol - 1);
    ok(Other != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    Sender = socket(AF_INET, SOCK_RAW, Protocol);
    ok(Sender != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Receiver, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Result = bind(Other, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Result = setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    ok(Result == 0, "setsockopt(SO_RCVTIMEO) failed with %d\n", WSAGetLastError());
    Timeout = 500;
    Result = setsockopt(Other, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    ok(Result == 0, "setsockopt(SO_RCVTIMEO) failed with %d\n", WSAGetLastError());

    Result = sendto(Sender, RAW_DATA, sizeof(RAW_DATA), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == sizeof(RAW_DATA), "Protocol %d: sendto returned %d, error %d\n", Protocol, Result, WSAGetLastError());

    /* With the IP header */
    Length = recv(Receiver, (char *)Buffer, sizeof(Buffer), 0);
    ok(Length == 20 + (int)sizeof(RAW_DATA), "Protocol %d: recv returned %d, error %d\n",
       Protocol, Length, WSAGetLastError());
    if (Length == 20 + (int)sizeof(RAW_DATA))
    {
        ok(Buffer[0] == 0x45 && Buffer[9] == Protocol, "Protocol %d: IP header %02x, protocol %u\n",
           Protocol, Buffer[0], Buffer[9]);
        ok(!memcmp(&Buffer[20], RAW_DATA, sizeof(RAW_DATA)), "Protocol %d: wrong data\n", Protocol);
    }

    Length = recv(Other, (char *)Buffer, sizeof(Buffer), 0);
    ok(Length == SOCKET_ERROR && WSAGetLastError() == WSAETIMEDOUT,
       "Protocol %d: the socket of protocol %d received %d, error %d\n",
       Protocol, Protocol - 1, Length, WSAGetLastError());

    closesocket(Sender);
    closesocket(Other);
    closesocket(Receiver);
}

/* A raw socket of IPPROTO_UDP is a raw socket like any other (TCP/IP raw
 * sockets in the Windows docs): without IP_HDRINCL the stack builds the IP
 * header, and the caller gives the UDP header with the data */
#define RAW_UDP_DATA "raw udp"
static
VOID
TestRawUdp(void)
{
    SOCKET Sender, Receiver;
    struct sockaddr_in Address, From;
    UCHAR Datagram[8 + sizeof(RAW_UDP_DATA)];
    char Buffer[256];
    DWORD Timeout = 3000;
    int Length, Result;

    Sender = socket(AF_INET, SOCK_RAW, IPPROTO_UDP);
    if (Sender == INVALID_SOCKET)
    {
        skip("No raw socket: %d\n", WSAGetLastError());
        return;
    }
    Receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Receiver != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Result = bind(Receiver, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 0, "bind failed with %d\n", WSAGetLastError());
    Length = sizeof(Address);
    Result = getsockname(Receiver, (struct sockaddr *)&Address, &Length);
    ok(Result == 0, "getsockname failed with %d\n", WSAGetLastError());
    Result = setsockopt(Receiver, SOL_SOCKET, SO_RCVTIMEO, (const char *)&Timeout, sizeof(Timeout));
    ok(Result == 0, "setsockopt(SO_RCVTIMEO) failed with %d\n", WSAGetLastError());

    /* Source port 1042, the receiver's port, no checksum */
    *(USHORT *)&Datagram[0] = htons(1042);
    *(USHORT *)&Datagram[2] = Address.sin_port;
    *(USHORT *)&Datagram[4] = htons(sizeof(Datagram));
    *(USHORT *)&Datagram[6] = 0;
    memcpy(&Datagram[8], RAW_UDP_DATA, sizeof(RAW_UDP_DATA));
    Result = sendto(Sender, (const char *)Datagram, sizeof(Datagram), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == sizeof(Datagram), "sendto returned %d, error %d\n", Result, WSAGetLastError());

    Length = sizeof(From);
    ZeroMemory(&From, sizeof(From));
    Result = recvfrom(Receiver, Buffer, sizeof(Buffer), 0, (struct sockaddr *)&From, &Length);
    ok(Result == sizeof(RAW_UDP_DATA), "recvfrom returned %d, error %d\n", Result, WSAGetLastError());
    if (Result == sizeof(RAW_UDP_DATA))
        ok(!memcmp(Buffer, RAW_UDP_DATA, sizeof(RAW_UDP_DATA)), "Wrong data\n");
    ok(From.sin_port == htons(1042), "From port %u\n", ntohs(From.sin_port));

    closesocket(Receiver);
    closesocket(Sender);
}

/* Keep-alive is a connection's (SO_KEEPALIVE and SIO_KEEPALIVE_VALS in the
 * Windows docs): a socket of another type than a stream socket answers
 * WSAENOPROTOOPT, a raw socket of protocol IPPROTO_TCP too */
static
VOID
TestKeepAliveType(
    _In_ int Type,
    _In_ int Protocol)
{
    struct tcp_keepalive KeepAlive = { 1, 60000, 1000 };
    SOCKET Socket;
    DWORD Value, Bytes;
    int Length, Result;

    Socket = socket(AF_INET, Type, Protocol);
    if (Socket == INVALID_SOCKET)
    {
        skip("socket(%d, %d) failed with %d\n", Type, Protocol, WSAGetLastError());
        return;
    }

    Result = SetOption(Socket, SOL_SOCKET, SO_KEEPALIVE, 1, sizeof(DWORD));
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAENOPROTOOPT,
       "Type %d protocol %d: setsockopt(SO_KEEPALIVE) returned %d, error %d\n",
       Type, Protocol, Result, WSAGetLastError());

    Length = sizeof(Value);
    Result = GetOption(Socket, SOL_SOCKET, SO_KEEPALIVE, &Value, &Length);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAENOPROTOOPT,
       "Type %d protocol %d: getsockopt(SO_KEEPALIVE) returned %d, error %d\n",
       Type, Protocol, Result, WSAGetLastError());

    /* Not WSAENOPROTOOPT like the option (verified on Windows 8.1) */
    Result = WSAIoctl(Socket, SIO_KEEPALIVE_VALS, &KeepAlive, sizeof(KeepAlive), NULL, 0, &Bytes, NULL, NULL);
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEOPNOTSUPP,
       "Type %d protocol %d: SIO_KEEPALIVE_VALS returned %d, error %d\n",
       Type, Protocol, Result, WSAGetLastError());

    closesocket(Socket);
}

/* A datagram that may not be fragmented and does not fit the MTU of the
 * interface it goes out of is not sent: WSAEMSGSIZE.  No Ethernet MTU is as
 * large as Data. */
static
VOID
TestDontFragmentSize(void)
{
    static char Data[12000];
    SOCKET Socket;
    struct sockaddr_in Address;
    int Result;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;

    /* Off the host (TEST-NET-1): out of a network interface */
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("192.0.2.1");
    Address.sin_port = htons(9);

    Result = sendto(Socket, Data, 1000, 0, (struct sockaddr *)&Address, sizeof(Address));
    if (Result == SOCKET_ERROR && WSAGetLastError() == WSAENETUNREACH)
    {
        skip("No route off the host\n");
        closesocket(Socket);
        return;
    }
    ok(Result == 1000, "sendto returned %d, error %d\n", Result, WSAGetLastError());

    Result = SetOption(Socket, IPPROTO_IP, IP_DONTFRAGMENT, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    Result = sendto(Socket, Data, 1000, 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == 1000, "DF: sendto of 1000 bytes returned %d, error %d\n", Result, WSAGetLastError());
    Result = sendto(Socket, Data, sizeof(Data), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE,
       "DF: sendto of %u bytes returned %d, error %d\n", (UINT)sizeof(Data), Result, WSAGetLastError());

    Result = SetOption(Socket, IPPROTO_IP, IP_DONTFRAGMENT, 0, sizeof(DWORD));
    ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    Result = sendto(Socket, Data, sizeof(Data), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == sizeof(Data), "sendto of %u bytes returned %d, error %d\n", (UINT)sizeof(Data), Result, WSAGetLastError());

    closesocket(Socket);
}

/* A socket WSADuplicateSocket() made before the socket it is of was bound
 * has the address object that socket gets: an option set on it, before or
 * after, is on that address object.  IP_DONTFRAGMENT shows: a datagram
 * larger than any MTU is then not sent.  The duplicate itself cannot send
 * though: on Windows 8.1 it still takes itself for unbound, and its implicit
 * bind fails with WSAEINVAL. */
static
VOID
TestDuplicateUnbound(
    _In_ BOOL SetBeforeBind)
{
    static char Data[12000];
    SOCKET Socket, Duplicate;
    struct sockaddr_in Address;
    WSAPROTOCOL_INFOW Info;
    int Result;

    Socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    ok(Socket != INVALID_SOCKET, "socket failed with %d\n", WSAGetLastError());
    if (Socket == INVALID_SOCKET)
        return;
    Result = WSADuplicateSocketW(Socket, GetCurrentProcessId(), &Info);
    ok(Result == 0, "WSADuplicateSocketW failed with %d\n", WSAGetLastError());
    Duplicate = WSASocketW(FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, FROM_PROTOCOL_INFO, &Info, 0, 0);
    ok(Duplicate != INVALID_SOCKET, "WSASocketW failed with %d\n", WSAGetLastError());
    if (Duplicate == INVALID_SOCKET)
    {
        closesocket(Socket);
        return;
    }

    if (SetBeforeBind)
    {
        Result = SetOption(Duplicate, IPPROTO_IP, IP_DONTFRAGMENT, 1, sizeof(DWORD));
        ok(Result == 0, "setsockopt(IP_DONTFRAGMENT) failed with %d\n", WSAGetLastError());
    }

    /* The socket, not the duplicate, gets bound, by sending off the host */
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = inet_addr("192.0.2.1");
    Address.sin_port = htons(9);
    Result = sendto(Socket, Data, 100, 0, (struct sockaddr *)&Address, sizeof(Address));
    if (Result == SOCKET_ERROR && WSAGetLastError() == WSAENETUNREACH)
    {
        skip("No route off the host\n");
        goto Close;
    }
    ok(Result == 100, "sendto returned %d, error %d\n", Result, WSAGetLastError());

    /* Any option set on the duplicate now; the one set before is on the
     * address object too */
    Result = SetOption(Duplicate, IPPROTO_IP, SetBeforeBind ? IP_TTL : IP_DONTFRAGMENT, 1, sizeof(DWORD));
    ok(Result == 0, "setsockopt failed with %d\n", WSAGetLastError());

    Result = sendto(Duplicate, Data, sizeof(Data), 0, (struct sockaddr *)&Address, sizeof(Address));
    todo_ros ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEINVAL,
       "Before bind %d: sendto on the duplicate returned %d, error %d\n", SetBeforeBind, Result, WSAGetLastError());
    Result = sendto(Socket, Data, sizeof(Data), 0, (struct sockaddr *)&Address, sizeof(Address));
    ok(Result == SOCKET_ERROR && WSAGetLastError() == WSAEMSGSIZE,
       "Before bind %d: sendto on the socket returned %d, error %d\n", SetBeforeBind, Result, WSAGetLastError());

Close:
    closesocket(Duplicate);
    closesocket(Socket);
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
    TestHeaderIncludeData();
    TestUnknown();
    TestTcpLevel(SOCK_DGRAM, IPPROTO_UDP);
    TestTcpLevel(SOCK_RAW, IPPROTO_RAW);
    TestMulticast();
    TestRawProtocol(253);
    TestRawUdp();
    TestKeepAliveType(SOCK_DGRAM, IPPROTO_UDP);
    TestKeepAliveType(SOCK_RAW, IPPROTO_TCP);
    TestKeepAliveType(SOCK_RAW, IPPROTO_ICMP);
    TestDontFragmentSize();
    TestDuplicateUnbound(FALSE);
    TestDuplicateUnbound(TRUE);
    TestStreamTtl();
    TestDuplicate(FALSE);
    TestDuplicate(TRUE);

    WSACleanup();
}
