/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Tests that an RPC server answers with the call_id it was sent
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 *
 * A connection-oriented RPC reply (bind_ack, response, fault) carries the
 * call_id of the PDU it answers.  Clients other than rpcrt4's own, such as
 * Samba's, number their calls from 1 for the bind and drop a response whose
 * call_id does not match.  The test talks raw DCE/RPC over a named pipe to
 * an rpcrt4 server in this process.
 */

#include <apitest.h>
#include <rpc.h>
#include <strsafe.h>
#include "waitlisten_s.h"

#define PTYPE_RESPONSE  2
#define PTYPE_FAULT     3
#define PTYPE_BIND      11
#define PTYPE_BIND_ACK  12

/* s_Ping is in RpcMgmtWaitServerListen.c */

static const BYTE InterfaceSyntax[20] =
{
    /* 5f1a7c2e-6010-4c1e-9a01-7e57da7a0601, version 1.0 */
    0x2e, 0x7c, 0x1a, 0x5f, 0x10, 0x60, 0x1e, 0x4c,
    0x9a, 0x01, 0x7e, 0x57, 0xda, 0x7a, 0x06, 0x01,
    0x01, 0x00, 0x00, 0x00
};

static const BYTE NdrSyntax[20] =
{
    /* 8a885d04-1ceb-11c9-9fe8-08002b104860, version 2 */
    0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11,
    0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60,
    0x02, 0x00, 0x00, 0x00
};

static void
PutHeader(PBYTE Pdu, BYTE Type, USHORT Length, ULONG CallId)
{
    Pdu[0] = 5;                 /* rpc_vers */
    Pdu[1] = 0;                 /* rpc_vers_minor */
    Pdu[2] = Type;
    Pdu[3] = 0x03;              /* first and last fragment */
    Pdu[4] = 0x10;              /* little-endian, ASCII, IEEE */
    Pdu[5] = Pdu[6] = Pdu[7] = 0;
    *(USHORT UNALIGNED *)&Pdu[8] = Length;
    *(USHORT UNALIGNED *)&Pdu[10] = 0;
    *(ULONG UNALIGNED *)&Pdu[12] = CallId;
}

static BOOL
Transact(HANDLE hPipe, PBYTE In, DWORD InLength, PBYTE Out, DWORD OutSize, PDWORD OutLength)
{
    BOOL Ret = TransactNamedPipe(hPipe, In, InLength, Out, OutSize, OutLength, NULL);
    ok(Ret, "TransactNamedPipe failed with %lu\n", GetLastError());
    if (Ret)
        ok(*OutLength >= 16, "reply is %lu bytes\n", *OutLength);
    return Ret && *OutLength >= 16;
}

START_TEST(CallId)
{
    WCHAR Endpoint[64], PipeName[80];
    BYTE Pdu[128], Reply[1024];
    DWORD Mode, Length;
    HANDLE hPipe;
    RPC_STATUS Status;

    StringCchPrintfW(Endpoint, ARRAYSIZE(Endpoint), L"\\pipe\\rostest_callid_%lu",
                     GetCurrentProcessId());
    StringCchPrintfW(PipeName, ARRAYSIZE(PipeName), L"\\\\.%s", Endpoint);

    Status = RpcServerUseProtseqEpW((RPC_WSTR)L"ncacn_np", RPC_C_PROTSEQ_MAX_REQS_DEFAULT,
                                    (RPC_WSTR)Endpoint, NULL);
    ok(Status == RPC_S_OK, "RpcServerUseProtseqEpW returned %ld\n", Status);
    Status = RpcServerRegisterIf(s_WaitListenTest_v1_0_s_ifspec, NULL, NULL);
    ok(Status == RPC_S_OK, "RpcServerRegisterIf returned %ld\n", Status);
    Status = RpcServerListen(1, RPC_C_LISTEN_MAX_CALLS_DEFAULT, TRUE);
    ok(Status == RPC_S_OK, "RpcServerListen returned %ld\n", Status);

    hPipe = CreateFileW(PipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(hPipe != INVALID_HANDLE_VALUE, "CreateFileW(%ls) failed with %lu\n",
       PipeName, GetLastError());
    if (hPipe == INVALID_HANDLE_VALUE)
        goto stop;
    Mode = PIPE_READMODE_MESSAGE;
    ok(SetNamedPipeHandleState(hPipe, &Mode, NULL, NULL),
       "SetNamedPipeHandleState failed with %lu\n", GetLastError());

    /* bind, call_id 7 */
    ZeroMemory(Pdu, sizeof(Pdu));
    PutHeader(Pdu, PTYPE_BIND, 72, 7);
    *(USHORT UNALIGNED *)&Pdu[16] = 4280;       /* max_xmit_frag */
    *(USHORT UNALIGNED *)&Pdu[18] = 4280;       /* max_recv_frag */
    Pdu[24] = 1;                                /* one presentation context */
    Pdu[30] = 1;                                /* one transfer syntax */
    CopyMemory(&Pdu[32], InterfaceSyntax, sizeof(InterfaceSyntax));
    CopyMemory(&Pdu[52], NdrSyntax, sizeof(NdrSyntax));
    if (Transact(hPipe, Pdu, 72, Reply, sizeof(Reply), &Length))
    {
        ok(Reply[2] == PTYPE_BIND_ACK, "bind reply type %u\n", Reply[2]);
        ok(*(ULONG UNALIGNED *)&Reply[12] == 7, "bind_ack call_id %lu, expected 7\n",
           *(ULONG UNALIGNED *)&Reply[12]);
    }

    /* Ping(41), call_id 9 */
    ZeroMemory(Pdu, sizeof(Pdu));
    PutHeader(Pdu, 0 /* request */, 28, 9);
    *(ULONG UNALIGNED *)&Pdu[16] = 4;           /* alloc_hint */
    *(USHORT UNALIGNED *)&Pdu[20] = 0;          /* context */
    *(USHORT UNALIGNED *)&Pdu[22] = 0;          /* opnum: Ping */
    *(LONG UNALIGNED *)&Pdu[24] = 41;
    if (Transact(hPipe, Pdu, 28, Reply, sizeof(Reply), &Length))
    {
        ok(Reply[2] == PTYPE_RESPONSE, "Ping reply type %u\n", Reply[2]);
        ok(*(ULONG UNALIGNED *)&Reply[12] == 9, "response call_id %lu, expected 9\n",
           *(ULONG UNALIGNED *)&Reply[12]);
        if (Reply[2] == PTYPE_RESPONSE && Length >= 28)
            ok(*(LONG UNALIGNED *)&Reply[24] == 42, "Ping returned %ld\n",
               *(LONG UNALIGNED *)&Reply[24]);
    }

    /* an operation the interface does not have, call_id 11: a fault */
    ZeroMemory(Pdu, sizeof(Pdu));
    PutHeader(Pdu, 0 /* request */, 28, 11);
    *(ULONG UNALIGNED *)&Pdu[16] = 4;
    *(USHORT UNALIGNED *)&Pdu[22] = 5;
    if (Transact(hPipe, Pdu, 28, Reply, sizeof(Reply), &Length))
    {
        ok(Reply[2] == PTYPE_FAULT, "bad opnum reply type %u\n", Reply[2]);
        ok(*(ULONG UNALIGNED *)&Reply[12] == 11, "fault call_id %lu, expected 11\n",
           *(ULONG UNALIGNED *)&Reply[12]);
        /* the server is still there: no further reply is queued */
    }

    CloseHandle(hPipe);

stop:
    Status = RpcMgmtStopServerListening(NULL);
    ok(Status == RPC_S_OK, "RpcMgmtStopServerListening returned %ld\n", Status);
    Status = RpcMgmtWaitServerListen();
    ok(Status == RPC_S_OK, "RpcMgmtWaitServerListen returned %ld\n", Status);
    Status = RpcServerUnregisterIf(s_WaitListenTest_v1_0_s_ifspec, NULL, FALSE);
    ok(Status == RPC_S_OK, "RpcServerUnregisterIf returned %ld\n", Status);
}
