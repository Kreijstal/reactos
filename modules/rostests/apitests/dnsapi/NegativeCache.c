/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test which DNS answers are remembered, and how long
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
static volatile LONG ServerRecords;       /* How many addresses it answers with */
static volatile LONG ServerAddress = 3;  /* The last byte of the first one */
static volatile LONG ServerTtl = 60;
static volatile LONG QueryCount;

static DWORD WINAPI ServerThread(PVOID Parameter)
{
    static const BYTE RecordTemplate[] =
    {
        0xC0, 0x0C,             /* The name in the question */
        0x00, 0x01, 0x00, 0x01, /* A, IN */
        0x00, 0x00, 0x00, 0x3C, /* TTL */
        0x00, 0x04, 10, 1, 2, 3
    };
    BYTE Packet[1024];
    struct sockaddr_in From;
    int FromLength, Length, i;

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
        Packet[7] = (BYTE)ServerRecords;
        for (i = 0; i < ServerRecords; i++)
        {
            CopyMemory(Packet + Length, RecordTemplate, sizeof(RecordTemplate));
            Packet[Length + 9] = (BYTE)ServerTtl;
            Packet[Length + 15] = (BYTE)(ServerAddress + i);
            Length += sizeof(RecordTemplate);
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
    ServerRecords = 0;
    Count = QueryCount;
    Status = Query(Name, &Address);
    ok(Status == Expected, "%s: status %ld, expected %ld\n", Name, Status, Expected);
    ok(QueryCount != Count, "%s: the server was not asked\n", Name);

    ServerRcode = RCODE_NONE;
    ServerRecords = 1;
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

/* Ask for a name; the answer starts at First, comes from the server if Asked is set */
static void Test_Answer_(int Line, PCSTR Name, ULONG Records, ULONG First, ULONG MaxTtl, BOOL Asked)
{
    PDNS_RECORD Answer = NULL, Record;
    ULONG Count = 0, Seen = 0, Last;
    LONG Queries = QueryCount;
    DNS_STATUS Status;

    Status = DnsQuery_A(Name, DNS_TYPE_A, DNS_QUERY_STANDARD, NULL, &Answer, NULL);
    ok_(__FILE__, Line)(Status == ERROR_SUCCESS, "%s: status %ld\n", Name, Status);
    ok_(__FILE__, Line)((QueryCount != Queries) == Asked, "%s: the server was %sasked\n", Name, Asked ? "not " : "");
    if (Status != ERROR_SUCCESS)
        return;
    for (Record = Answer; Record; Record = Record->pNext)
    {
        Count++;
        Last = ntohl(Record->Data.A.IpAddress) - 0x0A010200;
        ok_(__FILE__, Line)(Record->wType == DNS_TYPE_A, "%s: type %u\n", Name, Record->wType);
        ok_(__FILE__, Line)(Last >= First && Last < First + Records, "%s: address 0x%lx\n", Name, Record->Data.A.IpAddress);
        if (Last < 32)
            Seen |= 1 << Last;
        ok_(__FILE__, Line)(Record->dwTtl <= MaxTtl && Record->dwTtl + 5 >= MaxTtl,
                            "%s: TTL %lu, expected at most %lu\n", Name, Record->dwTtl, MaxTtl);
    }
    ok_(__FILE__, Line)(Count == Records, "%s: %lu addresses, expected %lu\n", Name, Count, Records);
    ok_(__FILE__, Line)(Seen == ((1u << Records) - 1) << First, "%s: addresses 0x%lx\n", Name, Seen);
    DnsRecordListFree(Answer, DnsFreeRecordList);
}
#define Test_Answer(Name, Records, First, MaxTtl, Asked) Test_Answer_(__LINE__, Name, Records, First, MaxTtl, Asked)

static void SetAnswer(LONG Records, LONG Address, LONG Ttl)
{
    ServerRcode = RCODE_NONE;
    ServerRecords = Records;
    ServerAddress = Address;
    ServerTtl = Ttl;
}

static void Test_Answers(void)
{
    PDNS_RECORD Records;
    PDNS_RECORDW RecordsW = NULL;
    struct hostent *Host;
    DNS_STATUS Status;

    /* An answer is remembered as long as it is valid */
    SetAnswer(1, 3, 3);
    Test_Answer("ttl.rostest.example", 1, 3, 3, TRUE);
    SetAnswer(1, 4, 60);
    Test_Answer("ttl.rostest.example", 1, 3, 3, FALSE);
    Sleep(3500);
    Test_Answer("ttl.rostest.example", 1, 4, 60, TRUE);
    Test_Answer("TTL.rostest.example", 1, 4, 60, FALSE);

    /* Or not at all */
    SetAnswer(1, 5, 0);
    Test_Answer("nottl.rostest.example", 1, 5, 0, TRUE);
    SetAnswer(1, 6, 0);
    Test_Answer("nottl.rostest.example", 1, 6, 0, TRUE);

    /* A name with several addresses */
    SetAnswer(3, 7, 60);
    Test_Answer("three.rostest.example", 3, 7, 60, TRUE);
    Test_Answer("three.rostest.example", 3, 7, 60, FALSE);
    Host = gethostbyname("three.rostest.example");
    ok(Host != NULL, "gethostbyname failed, error %d\n", WSAGetLastError());
    if (Host)
        ok(*(PULONG)Host->h_addr_list[0] == htonl(0x0A010207), "address 0x%lx\n", *(PULONG)Host->h_addr_list[0]);

    /* The name in a record is a whole string */
    Status = DnsQuery_W(L"1.0.0.127.in-addr.arpa.", DNS_TYPE_PTR, DNS_QUERY_STANDARD, NULL, (PDNS_RECORD*)&RecordsW, NULL);
    ok(Status == ERROR_SUCCESS, "PTR: status %ld\n", Status);
    if (Status == ERROR_SUCCESS && RecordsW)
    {
        ok(RecordsW->wType == DNS_TYPE_PTR, "PTR: type %u\n", RecordsW->wType);
        ok(wcscmp(RecordsW->Data.PTR.pNameHost, L"localhost") == 0, "PTR: %S\n", RecordsW->Data.PTR.pNameHost);
        DnsRecordListFree((PDNS_RECORD)RecordsW, DnsFreeRecordList);
    }

    /* The remembered address does not answer the question for something else */
    Records = NULL;
    Status = DnsQuery_A("three.rostest.example", DNS_TYPE_MX, DNS_QUERY_STANDARD, NULL, &Records, NULL);
    ok(Status != ERROR_SUCCESS, "There is no MX record, status %ld, type %d\n", Status, Records ? Records->wType : 0);
    if (Status == ERROR_SUCCESS && Records)
        DnsRecordListFree(Records, DnsFreeRecordList);
}

static void Test_Failures(void)
{
    Test_Failure("servfail.rostest.example", RCODE_SERVFAIL, DNS_ERROR_RCODE_SERVER_FAILURE, FALSE);
    Test_Failure("nxdomain.rostest.example", RCODE_NXDOMAIN, DNS_ERROR_RCODE_NAME_ERROR, TRUE);
    Test_Failure("nodata.rostest.example", RCODE_NONE, DNS_INFO_NO_RECORDS, TRUE);
}

static void RunWithServer(void (*Test)(void))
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
        Test();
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

START_TEST(NegativeCache)
{
    RunWithServer(Test_Failures);
}

START_TEST(AnswerCache)
{
    RunWithServer(Test_Answers);
}
