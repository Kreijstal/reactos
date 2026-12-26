/*
 * PROJECT:     ReactOS API Tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for getprotobyname and getprotobynumber
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#include "ws2_32.h"

#define THREADS 8
#define ROUNDS  200

static HANDLE StartEvent;
static LONG NameFailures, NumberFailures;

static DWORD WINAPI LookupThread(PVOID Parameter)
{
    struct protoent *Entry;
    ULONG i;

    WaitForSingleObject(StartEvent, INFINITE);
    for (i = 0; i < ROUNDS; i++)
    {
        Entry = getprotobyname("udp");
        if (!Entry || Entry->p_proto != IPPROTO_UDP)
            InterlockedIncrement(&NameFailures);

        Entry = getprotobynumber(IPPROTO_TCP);
        if (!Entry || strcmp(Entry->p_name, "tcp") != 0)
            InterlockedIncrement(&NumberFailures);
    }
    return 0;
}

START_TEST(getprotobyname)
{
    HANDLE Threads[THREADS];
    struct protoent *Entry;
    WSADATA WsaData;
    ULONG i;

    ok(WSAStartup(MAKEWORD(2, 2), &WsaData) == 0, "WSAStartup failed\n");

    Entry = getprotobyname("udp");
    ok(Entry != NULL && Entry->p_proto == IPPROTO_UDP, "udp not found, error %d\n", WSAGetLastError());
    Entry = getprotobyname("nosuchprotocol");
    ok(Entry == NULL, "Found %s\n", Entry ? Entry->p_name : "");
    ok(WSAGetLastError() == WSANO_DATA, "Error %d\n", WSAGetLastError());

    /* Threads do not disturb each other */
    StartEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    for (i = 0; i < THREADS; i++)
    {
        Threads[i] = CreateThread(NULL, 0, LookupThread, NULL, 0, NULL);
        ok(Threads[i] != NULL, "CreateThread failed, error %lu\n", GetLastError());
    }
    SetEvent(StartEvent);
    ok(WaitForMultipleObjects(THREADS, Threads, TRUE, 60000) == WAIT_OBJECT_0, "The threads did not end\n");
    ok(NameFailures == 0, "%ld of %d lookups by name failed\n", NameFailures, THREADS * ROUNDS);
    ok(NumberFailures == 0, "%ld of %d lookups by number failed\n", NumberFailures, THREADS * ROUNDS);

    for (i = 0; i < THREADS; i++)
        CloseHandle(Threads[i]);
    CloseHandle(StartEvent);
    WSACleanup();
}
