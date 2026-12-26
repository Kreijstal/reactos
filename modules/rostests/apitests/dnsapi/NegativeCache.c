/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test which failed DNS queries are remembered
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windns.h>
#include <winreg.h>
#include <apitest.h>
#include <reactos/windns_undoc.h>

#define INTERFACES_KEY L"SYSTEM\\CurrentControlSet\\Services\\Tcpip\\Parameters\\Interfaces"
#define MAX_INTERFACES 32

#define RCODE_NONE      0
#define RCODE_SERVFAIL  2
#define RCODE_NXDOMAIN  3

typedef struct _SAVED_SERVER
{
    HKEY Key;
    BOOL Present;
    DWORD Type;
    DWORD Size;
    BYTE Data[512];
} SAVED_SERVER;

static SAVED_SERVER Saved[MAX_INTERFACES];
static ULONG SavedCount;

static SOCKET Server;
static volatile LONG ServerRcode;
static volatile LONG ServerHasRecord;
static volatile LONG QueryCount;

static DWORD WINAPI ServerThread(PVOID Parameter)
{
    static const BYTE Record[] =
    {
        0xC0, 0x0C,             /* The name in the question */
        0x00, 0x01, 0x00, 0x01, /* A, IN */
        0x00, 0x00, 0x00, 0x3C, /* TTL */
        0x00, 0x04, 10, 1, 2, 3
    };
    BYTE Packet[1024];
    struct sockaddr_in From;
    int FromLength, Length;

    for (;;)
    {
        FromLength = sizeof(From);
        Length = recvfrom(Server, (char*)Packet, 512, 0, (struct sockaddr*)&From, &FromLength);
        if (Length == SOCKET_ERROR)
        {
            if (WSAGetLastError() == WSAECONNRESET)
                continue;
            break;
        }
        if (Length < 12)
            continue;

        InterlockedIncrement(&QueryCount);
        Packet[2] |= 0x80;                          /* This is an answer */
        Packet[3] = 0x80 | (BYTE)ServerRcode;       /* Recursion available */
        Packet[6] = Packet[7] = 0;
        if (ServerHasRecord)
        {
            Packet[7] = 1;
            CopyMemory(Packet + Length, Record, sizeof(Record));
            Length += sizeof(Record);
        }
        sendto(Server, (char*)Packet, Length, 0, (struct sockaddr*)&From, FromLength);
    }

    return 0;
}

static BOOL UseServer(void)
{
    static const WCHAR Address[] = L"127.0.0.1";
    WCHAR Name[64];
    HKEY Interfaces;
    DWORD Index, NameLength;
    SAVED_SERVER *Save;
    BOOL Success = TRUE;

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, INTERFACES_KEY, 0, KEY_READ, &Interfaces) != ERROR_SUCCESS)
        return FALSE;

    for (Index = 0; SavedCount < MAX_INTERFACES; Index++)
    {
        NameLength = ARRAYSIZE(Name);
        if (RegEnumKeyExW(Interfaces, Index, Name, &NameLength, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;

        Save = &Saved[SavedCount];
        if (RegOpenKeyExW(Interfaces, Name, 0, KEY_READ | KEY_WRITE, &Save->Key) != ERROR_SUCCESS)
        {
            Success = FALSE;
            break;
        }
        Save->Size = sizeof(Save->Data);
        Save->Present = RegQueryValueExW(Save->Key, L"NameServer", NULL, &Save->Type,
                                         Save->Data, &Save->Size) == ERROR_SUCCESS;
        SavedCount++;
        if (RegSetValueExW(Save->Key, L"NameServer", 0, REG_SZ, (const BYTE*)Address, sizeof(Address)) != ERROR_SUCCESS)
            Success = FALSE;
    }

    RegCloseKey(Interfaces);
    return Success && SavedCount != 0;
}

static void RestoreServers(void)
{
    ULONG i;

    for (i = 0; i < SavedCount; i++)
    {
        if (Saved[i].Present)
            RegSetValueExW(Saved[i].Key, L"NameServer", 0, Saved[i].Type, Saved[i].Data, Saved[i].Size);
        else
            RegDeleteValueW(Saved[i].Key, L"NameServer");
        RegCloseKey(Saved[i].Key);
    }
}

static DNS_STATUS Query(PCSTR Name, IP4_ADDRESS *Address)
{
    PDNS_RECORD Records = NULL;
    DNS_STATUS Status;

    *Address = 0;
    Status = DnsQuery_A(Name, DNS_TYPE_A, DNS_QUERY_STANDARD, NULL, &Records, NULL);
    if (Status == ERROR_SUCCESS && Records)
    {
        *Address = Records->Data.A.IpAddress;
        DnsRecordListFree(Records, DnsFreeRecordList);
    }
    return Status;
}

/* Ask twice for a name; the server knows it only the second time */
static void Test_Failure(PCSTR Name, LONG Rcode, DNS_STATUS Expected, BOOL Remembered)
{
    IP4_ADDRESS Address;
    DNS_STATUS Status;
    LONG Count;

    ServerRcode = Rcode;
    ServerHasRecord = FALSE;
    Count = QueryCount;
    Status = Query(Name, &Address);
    ok(Status == Expected, "%s: status %ld, expected %ld\n", Name, Status, Expected);
    ok(QueryCount != Count, "%s: the server was not asked\n", Name);

    ServerRcode = RCODE_NONE;
    ServerHasRecord = TRUE;
    Count = QueryCount;
    Status = Query(Name, &Address);
    if (Remembered)
    {
        ok(Status == Expected, "%s: second status %ld, expected %ld\n", Name, Status, Expected);
        ok(QueryCount == Count, "%s: the server was asked again\n", Name);
    }
    else
    {
        ok(Status == ERROR_SUCCESS, "%s: second status %ld\n", Name, Status);
        ok(Address == htonl(0x0A010203), "%s: address 0x%lx\n", Name, Address);
    }
}

START_TEST(NegativeCache)
{
    struct sockaddr_in Address;
    WSADATA WsaData;
    HANDLE Thread;

    if (!is_reactos())
    {
        skip("The DNS client of Windows does not read the servers from the registry for every query\n");
        return;
    }

    ok(WSAStartup(MAKEWORD(2, 2), &WsaData) == 0, "WSAStartup failed\n");
    Server = socket(AF_INET, SOCK_DGRAM, 0);
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_port = htons(53);
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (Server == INVALID_SOCKET || bind(Server, (struct sockaddr*)&Address, sizeof(Address)) != 0)
    {
        skip("Cannot be a DNS server, error %d\n", WSAGetLastError());
        WSACleanup();
        return;
    }

    Thread = CreateThread(NULL, 0, ServerThread, NULL, 0, NULL);
    ok(Thread != NULL, "CreateThread failed, error %lu\n", GetLastError());

    if (UseServer())
    {
        DnsFlushResolverCache();
        Test_Failure("servfail.rostest.example", RCODE_SERVFAIL, DNS_ERROR_RCODE_SERVER_FAILURE, FALSE);
        Test_Failure("nxdomain.rostest.example", RCODE_NXDOMAIN, DNS_ERROR_RCODE_NAME_ERROR, TRUE);
        Test_Failure("nodata.rostest.example", RCODE_NONE, DNS_INFO_NO_RECORDS, TRUE);
    }
    else
    {
        skip("Cannot set the DNS server\n");
    }
    RestoreServers();
    DnsFlushResolverCache();

    closesocket(Server);
    if (Thread)
    {
        WaitForSingleObject(Thread, 5000);
        CloseHandle(Thread);
    }
    WSACleanup();
}
