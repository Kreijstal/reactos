/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for the buffers and the entity list of IOCTL_TCP_QUERY_INFORMATION_EX
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include <apitest.h>

#define WIN32_NO_STATUS
#include <winsock2.h>
#include <winioctl.h>
#include <ndk/iofuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/rtlfuncs.h>
#include <tdiinfo.h>
#include <tcpioctl.h>

/* The kernel maps this page writable at another address, so that an accepted
 * kernel address shows here without damage */
#define SHARED_DATA_OFFSET 0xFF0
#define USER_SHARED_ADDRESS ((volatile ULONG *)(ULONG_PTR)(0x7FFE0000 + SHARED_DATA_OFFSET))
#ifdef _WIN64
#define KERNEL_SHARED_ADDRESS ((PVOID)(0xFFFFF78000000000ULL + SHARED_DATA_OFFSET))
#else
#define KERNEL_SHARED_ADDRESS ((PVOID)(ULONG_PTR)(0xFFDF0000 + SHARED_DATA_OFFSET))
#endif

/* More than the entity list had room for */
#define SOCKET_COUNT 2000

static NTSTATUS
Query(HANDLE Device, PVOID Input, PVOID Output, ULONG Length, PULONG_PTR Information)
{
    IO_STATUS_BLOCK Iosb = {{0}};
    NTSTATUS Status;

    Status = NtDeviceIoControlFile(Device, NULL, NULL, NULL, &Iosb, IOCTL_TCP_QUERY_INFORMATION_EX,
                                   Input, sizeof(TCP_REQUEST_QUERY_INFORMATION_EX), Output, Length);
    if (Status == STATUS_PENDING)
    {
        NtWaitForSingleObject(Device, FALSE, NULL);
        Status = Iosb.Status;
    }
    *Information = NT_SUCCESS(Status) ? Iosb.Information : 0;
    return Status;
}

static VOID
TestBuffers(HANDLE Device)
{
    TCP_REQUEST_QUERY_INFORMATION_EX Request;
    TDIEntityID Entities[64], First;
    ULONG_PTR Needed, Length;
    ULONG Type = 0xCCCCCCCC, Before, Value[2];
    NTSTATUS Status;

    ZeroMemory(&Request, sizeof(Request));
    Request.ID.toi_class = INFO_CLASS_GENERIC;
    Request.ID.toi_type = INFO_TYPE_PROVIDER;
    Request.ID.toi_id = ENTITY_LIST_ID;
    Request.ID.toi_entity.tei_entity = GENERIC_ENTITY;

    /* The needed length */
    Status = Query(Device, &Request, NULL, 0, &Needed);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Needed > sizeof(ULONG) && Needed % sizeof(TDIEntityID) == 0, "Needed is %lu\n", (ULONG)Needed);

    /* Nothing but the length comes back if the list does not fit */
    Value[0] = Value[1] = 0xCCCCCCCC;
    Status = Query(Device, &Request, Value, sizeof(Value[0]), &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length >= sizeof(TDIEntityID), "Length is %lu\n", (ULONG)Length);
    ok(Value[0] == 0xCCCCCCCC && Value[1] == 0xCCCCCCCC, "Got %08lx %08lx\n", Value[0], Value[1]);

    Status = Query(Device, &Request, Entities, sizeof(Entities), &Length);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status) || Length < sizeof(TDIEntityID) || Length > sizeof(Entities))
    {
        skip("No entities (%lu bytes)\n", (ULONG)Length);
        return;
    }
    First = Entities[0];

    Request.ID.toi_id = ENTITY_TYPE_ID;
    Request.ID.toi_entity = First;
    Status = Query(Device, &Request, &Type, sizeof(Type), &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length == sizeof(Type), "Length is %lu\n", (ULONG)Length);
    ok(Type != 0xCCCCCCCC, "No type\n");

    /* A program can not have the result written to the kernel */
    Before = *USER_SHARED_ADDRESS;
    Status = Query(Device, &Request, KERNEL_SHARED_ADDRESS, sizeof(Type), &Length);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);
    ok(*USER_SHARED_ADDRESS == Before, "The kernel wrote %08lx, before %08lx\n",
       *USER_SHARED_ADDRESS, Before);

    /* nor have the request read from there */
    Status = Query(Device, (PUCHAR)KERNEL_SHARED_ADDRESS - 0x400, &Type, sizeof(Type), &Length);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);
    Status = Query(Device, (PUCHAR)KERNEL_SHARED_ADDRESS - 0x400, NULL, 0, &Length);
    ok_hex(Status, STATUS_ACCESS_VIOLATION);
}

/* Every socket with an address is an entity */
static VOID
TestManySockets(HANDLE Device)
{
    TCP_REQUEST_QUERY_INFORMATION_EX Request;
    struct sockaddr_in Address;
    TDIEntityID *Entities;
    ULONG_PTR Before, Length;
    ULONG Size, Count, i, j, Duplicates = 0;
    SOCKET *Sockets;
    NTSTATUS Status;
    WSADATA Data;

    ok_int(WSAStartup(MAKEWORD(2, 2), &Data), 0);
    ZeroMemory(&Request, sizeof(Request));
    Request.ID.toi_class = INFO_CLASS_GENERIC;
    Request.ID.toi_type = INFO_TYPE_PROVIDER;
    Request.ID.toi_id = ENTITY_LIST_ID;
    Request.ID.toi_entity.tei_entity = GENERIC_ENTITY;
    Status = Query(Device, &Request, NULL, 0, &Before);
    ok_hex(Status, STATUS_SUCCESS);

    Size = (ULONG)Before + (SOCKET_COUNT + 1000) * sizeof(TDIEntityID);
    Sockets = HeapAlloc(GetProcessHeap(), 0, SOCKET_COUNT * sizeof(*Sockets));
    Entities = HeapAlloc(GetProcessHeap(), 0, Size);
    if (!Sockets || !Entities)
    {
        skip("Out of memory\n");
        goto Cleanup;
    }

    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    for (Count = 0; Count < SOCKET_COUNT; Count++)
    {
        Sockets[Count] = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (Sockets[Count] == INVALID_SOCKET)
            break;
        if (bind(Sockets[Count], (struct sockaddr *)&Address, sizeof(Address)) != 0)
        {
            closesocket(Sockets[Count]);
            break;
        }
    }
    ok(Count == SOCKET_COUNT, "Only %lu sockets, error %d\n", Count, WSAGetLastError());

    Status = Query(Device, &Request, Entities, Size, &Length);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length <= Size, "%lu bytes do not fit in %lu\n", (ULONG)Length, Size);
    if (NT_SUCCESS(Status) && Length <= Size)
    {
        ok(Length / sizeof(TDIEntityID) >= Count, "%lu entities, %lu sockets\n",
           (ULONG)(Length / sizeof(TDIEntityID)), Count);
        for (i = 0; i < Length / sizeof(TDIEntityID); i++)
        {
            for (j = 0; j < i; j++)
            {
                if (Entities[i].tei_entity == Entities[j].tei_entity &&
                    Entities[i].tei_instance == Entities[j].tei_instance)
                {
                    Duplicates++;
                }
            }
        }
        ok(Duplicates == 0, "%lu entities are not unique\n", Duplicates);
    }

    while (Count != 0)
        closesocket(Sockets[--Count]);

    /* Other programs have sockets too */
    for (i = 0; i < 50; i++)
    {
        Status = Query(Device, &Request, NULL, 0, &Length);
        if (!NT_SUCCESS(Status) || Length <= Before + 100 * sizeof(TDIEntityID))
            break;
        Sleep(100);
    }
    ok_hex(Status, STATUS_SUCCESS);
    ok(Length <= Before + 100 * sizeof(TDIEntityID), "%lu entities, before %lu\n",
       (ULONG)(Length / sizeof(TDIEntityID)), (ULONG)(Before / sizeof(TDIEntityID)));

Cleanup:
    if (Entities)
        HeapFree(GetProcessHeap(), 0, Entities);
    if (Sockets)
        HeapFree(GetProcessHeap(), 0, Sockets);
    WSACleanup();
}

START_TEST(TcpQuery)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(L"\\Device\\Tcp");
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK Iosb;
    HANDLE Device;
    NTSTATUS Status;

    InitializeObjectAttributes(&ObjectAttributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtCreateFile(&Device, FILE_READ_DATA | SYNCHRONIZE, &ObjectAttributes, &Iosb, NULL,
                          FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF, 0, NULL, 0);
    ok_hex(Status, STATUS_SUCCESS);
    if (!NT_SUCCESS(Status))
    {
        skip("No TCP device\n");
        return;
    }

    TestBuffers(Device);
    TestManySockets(Device);
    NtClose(Device);
}
