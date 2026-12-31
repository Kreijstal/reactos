/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS Ancillary Function Driver DLL
 * FILE:        dll/win32/msafd/misc/dllmain.c
 * PURPOSE:     DLL entry point
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 *              Alex Ionescu (alex@relsoft.net)
 *              Pierre Schweitzer (pierre@reactos.org)
 * REVISIONS:
 *              CSH 01/09-2000 Created
 *              Alex 16/07/2004 - Complete Rewrite
 */

#include <msafd.h>

#include <winuser.h>
#include <wchar.h>
#include <ws2ipdef.h>

HANDLE GlobalHeap;
WSPUPCALLTABLE Upcalls;
DWORD CatalogEntryId; /* CatalogEntryId for upcalls */
LPWPUCOMPLETEOVERLAPPEDREQUEST lpWPUCompleteOverlappedRequest;
PSOCKET_INFORMATION SocketListHead = NULL;
CRITICAL_SECTION SocketListLock;
LIST_ENTRY SockHelpersListHead = { NULL, NULL };
ULONG SockAsyncThreadRefCount;
HANDLE SockAsyncHelperAfdHandle;
HANDLE SockAsyncCompletionPort = NULL;
BOOLEAN SockAsyncSelectCalled;

#ifndef SIO_BSP_HANDLE
#define SIO_BSP_HANDLE          _WSAIOR(IOC_WS2, 27)
#define SIO_BSP_HANDLE_SELECT   _WSAIOR(IOC_WS2, 28)
#define SIO_BSP_HANDLE_POLL     _WSAIOR(IOC_WS2, 29)
#endif

#ifndef SIO_BASE_HANDLE
#define SIO_BASE_HANDLE         _WSAIOR(IOC_WS2, 34)
#endif

static
NTSTATUS
MsafdGetTdiHandles(
    _In_ PSOCKET_INFORMATION Socket,
    _In_ ULONG Flags);

static
VOID
MsafdImportHelperContext(
    _In_ PSOCKET_INFORMATION Socket);

/*
 * FUNCTION: Creates a new socket
 * ARGUMENTS:
 *     af             = Address family
 *     type           = Socket type
 *     protocol       = Protocol type
 *     lpProtocolInfo = Pointer to protocol information
 *     g              = Reserved
 *     dwFlags        = Socket flags
 *     lpErrno        = Address of buffer for error information
 * RETURNS:
 *     Created socket, or INVALID_SOCKET if it could not be created
 */
SOCKET
WSPAPI
WSPSocket(int AddressFamily,
          int SocketType,
          int Protocol,
          LPWSAPROTOCOL_INFOW lpProtocolInfo,
          GROUP g,
          DWORD dwFlags,
          LPINT lpErrno)
{
    OBJECT_ATTRIBUTES           Object;
    IO_STATUS_BLOCK             IOSB;
    USHORT                      SizeOfPacket;
    ULONG                       SizeOfEA;
    PAFD_CREATE_PACKET          AfdPacket;
    HANDLE                      Sock;
    PSOCKET_INFORMATION         Socket = NULL;
    PFILE_FULL_EA_INFORMATION   EABuffer = NULL;
    PHELPER_DATA                HelperData;
    PVOID                       HelperDLLContext;
    DWORD                       HelperEvents;
    UNICODE_STRING              TransportName = { 0, 0, NULL };
    UNICODE_STRING              DevName;
    LARGE_INTEGER               GroupData;
    INT                         Status;
    PSOCK_SHARED_INFO           SharedData = NULL;

    TRACE("Creating Socket, getting TDI Name - AddressFamily (%d)  SocketType (%d)  Protocol (%d).\n",
        AddressFamily, SocketType, Protocol);

    if (lpProtocolInfo && lpProtocolInfo->dwServiceFlags3 != 0 && lpProtocolInfo->dwServiceFlags4 != 0)
    {
        /* Duplpicating socket from different process */
        if (UlongToPtr(lpProtocolInfo->dwServiceFlags3) == INVALID_HANDLE_VALUE)
        {
            Status = WSAEINVAL;
            goto error;
        }
        if (UlongToPtr(lpProtocolInfo->dwServiceFlags4) == INVALID_HANDLE_VALUE)
        {
            Status = WSAEINVAL;
            goto error;
        }
        SharedData = MapViewOfFile(UlongToPtr(lpProtocolInfo->dwServiceFlags3),
                                   FILE_MAP_ALL_ACCESS,
                                   0,
                                   0,
                                   sizeof(SOCK_SHARED_INFO));
        if (!SharedData)
        {
            Status = WSAEINVAL;
            goto error;
        }
        InterlockedIncrement(&SharedData->RefCount);
        AddressFamily = SharedData->AddressFamily;
        SocketType = SharedData->SocketType;
        Protocol = SharedData->Protocol;
    }

    if (AddressFamily == AF_UNSPEC && SocketType == 0 && Protocol == 0)
    {
        Status = WSAEINVAL;
        goto error;
    }

    /* Set the defaults */
    if (AddressFamily == AF_UNSPEC)
        AddressFamily = AF_INET;

    if (SocketType == 0)
    {
        switch (Protocol)
        {
        case IPPROTO_TCP:
            SocketType = SOCK_STREAM;
            break;
        case IPPROTO_UDP:
            SocketType = SOCK_DGRAM;
            break;
        case IPPROTO_RAW:
            SocketType = SOCK_RAW;
            break;
        default:
            TRACE("Unknown Protocol (%d). We will try SOCK_STREAM.\n", Protocol);
            SocketType = SOCK_STREAM;
            break;
        }
    }

    if (Protocol == 0 && AddressFamily != AF_UNIX)
    {
        switch (SocketType)
        {
        case SOCK_STREAM:
            Protocol = IPPROTO_TCP;
            break;
        case SOCK_DGRAM:
            Protocol = IPPROTO_UDP;
            break;
        case SOCK_RAW:
            Protocol = IPPROTO_RAW;
            break;
        default:
            TRACE("Unknown SocketType (%d). We will try IPPROTO_TCP.\n", SocketType);
            Protocol = IPPROTO_TCP;
            break;
        }
    }

    /* Get Helper Data and Transport */
    Status = SockGetTdiName (&AddressFamily,
                             &SocketType,
                             &Protocol,
                             g,
                             dwFlags,
                             &TransportName,
                             &HelperDLLContext,
                             &HelperData,
                             &HelperEvents);

    /* Check for error */
    if (Status != NO_ERROR)
    {
        ERR("SockGetTdiName: Status %x\n", Status);
        goto error;
    }

    /* AFD Device Name */
    RtlInitUnicodeString(&DevName, L"\\Device\\Afd\\Endpoint");

    /* Set Socket Data */
    Socket = HeapAlloc(GlobalHeap, 0, sizeof(*Socket));
    if (!Socket)
    {
        Status = WSAENOBUFS;
        goto error;
    }
    RtlZeroMemory(Socket, sizeof(*Socket));
    InitializeCriticalSection(&Socket->Lock);
    /* The reference of the process socket list */
    Socket->RefCount = 1;
    if (SharedData)
    {
        Socket->SharedData = SharedData;
        Socket->SharedDataHandle = UlongToHandle(lpProtocolInfo->dwServiceFlags3);
        Sock = UlongToHandle(lpProtocolInfo->dwServiceFlags4);
        Socket->Handle = (SOCKET)lpProtocolInfo->dwServiceFlags4;
    }
    else
    {
        Socket->SharedDataHandle = INVALID_HANDLE_VALUE;
        Socket->SharedData = HeapAlloc(GlobalHeap, 0, sizeof(*Socket->SharedData));
        if (!Socket->SharedData)
        {
            Status = WSAENOBUFS;
            goto error;
        }
        RtlZeroMemory(Socket->SharedData, sizeof(*Socket->SharedData));
        Socket->HeapSharedData = Socket->SharedData;
        Socket->SharedData->State = SocketOpen;
        Socket->SharedData->RefCount = 1L;
        Socket->SharedData->Listening = FALSE;
        Socket->SharedData->AddressFamily = AddressFamily;
        Socket->SharedData->SocketType = SocketType;
        Socket->SharedData->Protocol = Protocol;
        Socket->SharedData->SizeOfLocalAddress = HelperData->MaxWSAddressLength;
        Socket->SharedData->SizeOfRemoteAddress = HelperData->MaxWSAddressLength;
        Socket->SharedData->UseDelayedAcceptance = HelperData->UseDelayedAcceptance;
        Socket->SharedData->CreateFlags = dwFlags;
        Socket->SharedData->ServiceFlags1 = lpProtocolInfo->dwServiceFlags1;
        Socket->SharedData->ProviderFlags = lpProtocolInfo->dwProviderFlags;
        Socket->SharedData->UseSAN = FALSE;
        Socket->SharedData->NonBlocking = FALSE; /* Sockets start blocking */
        Socket->SharedData->RecvTimeout = 0;
        Socket->SharedData->SendTimeout = 0;
        Socket->SharedData->OobInline = FALSE;

        /* Ask alex about this */
        if( Socket->SharedData->SocketType == SOCK_DGRAM ||
            Socket->SharedData->SocketType == SOCK_RAW )
        {
            TRACE("Connectionless socket\n");
            Socket->SharedData->ServiceFlags1 |= XP1_CONNECTIONLESS;
        }
        Socket->Handle = INVALID_SOCKET;
    }

    Socket->HelperContext = HelperDLLContext;
    Socket->HelperData = HelperData;
    Socket->HelperEvents = HelperEvents;
    Socket->LocalAddress = &Socket->SharedData->WSLocalAddress;
    Socket->RemoteAddress = &Socket->SharedData->WSRemoteAddress;
    Socket->SanData = NULL;
    RtlCopyMemory(&Socket->ProtocolInfo, lpProtocolInfo, sizeof(Socket->ProtocolInfo));
    /* dwServiceFlags3/dwServiceFlags4 are msafd's private channel for the
     * WSPDuplicateSocket -> WSPSocket handoff (the duplicated SharedData mapping
     * and AFD handle). They are meaningful only for the single WSPSocket() call
     * that consumes them; they must not persist in the socket's stored
     * ProtocolInfo. Otherwise reusing that ProtocolInfo to create another socket
     * (e.g. WSPAccept passing &Socket->ProtocolInfo to WSPSocket) re-enters the
     * duplicate path above and hands back this socket's own handle instead of a
     * fresh one -- which made accept() on a post-fork (Cygwin/MSYS2) listening
     * socket return the listener itself (NewFileObject == FileObject in
     * AfdAccept). WSPDuplicateSocket always repopulates these fields, so clearing
     * the stored copy is safe. */
    Socket->ProtocolInfo.dwServiceFlags3 = 0;
    Socket->ProtocolInfo.dwServiceFlags4 = 0;
    if (SharedData)
    {
        /* A duplicate is the socket it is of: it has that socket's TDI
         * objects and helper context */
        MsafdGetTdiHandles(Socket, AFD_ADDRESS_HANDLE | AFD_CONNECTION_HANDLE);
        MsafdImportHelperContext(Socket);
        goto ok;
    }

    /* Packet Size */
    SizeOfPacket = TransportName.Length + sizeof(AFD_CREATE_PACKET) + sizeof(WCHAR);

    /* EA Size */
    SizeOfEA = SizeOfPacket + sizeof(FILE_FULL_EA_INFORMATION) + AFD_PACKET_COMMAND_LENGTH;

    /* Set up EA Buffer */
    EABuffer = HeapAlloc(GlobalHeap, 0, SizeOfEA);
    if (!EABuffer)
    {
        Status = WSAENOBUFS;
        goto error;
    }

    RtlZeroMemory(EABuffer, SizeOfEA);
    EABuffer->NextEntryOffset = 0;
    EABuffer->Flags = 0;
    EABuffer->EaNameLength = AFD_PACKET_COMMAND_LENGTH;
    RtlCopyMemory (EABuffer->EaName,
                   AfdCommand,
                   AFD_PACKET_COMMAND_LENGTH + 1);
    EABuffer->EaValueLength = SizeOfPacket;

    /* Set up AFD Packet */
    AfdPacket = (PAFD_CREATE_PACKET)(EABuffer->EaName + EABuffer->EaNameLength + 1);
    AfdPacket->SizeOfTransportName = TransportName.Length;
    RtlCopyMemory (AfdPacket->TransportName,
                   TransportName.Buffer,
                   TransportName.Length + sizeof(WCHAR));
    AfdPacket->GroupID = g;
#if (_WIN32_WINNT >= 0x0600)
    AfdPacket->AddressFamily = AddressFamily;
    AfdPacket->SocketType = SocketType;
    AfdPacket->Protocol = Protocol;
#endif

    /* Set up Endpoint Flags */
    if ((Socket->SharedData->ServiceFlags1 & XP1_CONNECTIONLESS) != 0)
    {
        if ((SocketType != SOCK_DGRAM) && (SocketType != SOCK_RAW))
        {
            /* Only RAW or UDP can be Connectionless */
            Status = WSAEINVAL;
            goto error;
        }
        AfdPacket->EndpointFlags |= AFD_ENDPOINT_CONNECTIONLESS;
    }

    if ((Socket->SharedData->ServiceFlags1 & XP1_MESSAGE_ORIENTED) != 0)
    {
        if (SocketType == SOCK_STREAM)
        {
            if ((Socket->SharedData->ServiceFlags1 & XP1_PSEUDO_STREAM) == 0)
            {
                /* The Provider doesn't actually support Message Oriented Streams */
                Status = WSAEINVAL;
                goto error;
            }
        }
        AfdPacket->EndpointFlags |= AFD_ENDPOINT_MESSAGE_ORIENTED;
    }

    if (SocketType == SOCK_RAW) AfdPacket->EndpointFlags |= AFD_ENDPOINT_RAW;

    if (dwFlags & (WSA_FLAG_MULTIPOINT_C_ROOT |
                   WSA_FLAG_MULTIPOINT_C_LEAF |
                   WSA_FLAG_MULTIPOINT_D_ROOT |
                   WSA_FLAG_MULTIPOINT_D_LEAF))
    {
        if ((Socket->SharedData->ServiceFlags1 & XP1_SUPPORT_MULTIPOINT) == 0)
        {
            /* The Provider doesn't actually support Multipoint */
            Status = WSAEINVAL;
            goto error;
        }
        AfdPacket->EndpointFlags |= AFD_ENDPOINT_MULTIPOINT;

        if (dwFlags & WSA_FLAG_MULTIPOINT_C_ROOT)
        {
            if (((Socket->SharedData->ServiceFlags1 & XP1_MULTIPOINT_CONTROL_PLANE) == 0)
                || ((dwFlags & WSA_FLAG_MULTIPOINT_C_LEAF) != 0))
            {
                /* The Provider doesn't support Control Planes, or you already gave a leaf */
                Status = WSAEINVAL;
                goto error;
            }
            AfdPacket->EndpointFlags |= AFD_ENDPOINT_C_ROOT;
        }

        if (dwFlags & WSA_FLAG_MULTIPOINT_D_ROOT)
        {
            if (((Socket->SharedData->ServiceFlags1 & XP1_MULTIPOINT_DATA_PLANE) == 0)
                || ((dwFlags & WSA_FLAG_MULTIPOINT_D_LEAF) != 0))
            {
                /* The Provider doesn't support Data Planes, or you already gave a leaf */
                Status = WSAEINVAL;
                goto error;
            }
            AfdPacket->EndpointFlags |= AFD_ENDPOINT_D_ROOT;
        }
    }

    /* Set up Object Attributes. Match Windows winsock: sockets default to
     * non-inheritable; callers that want CreateProcess(bInheritHandles=TRUE)
     * inheritance must SetHandleInformation explicitly, and POSIX layers
     * (Cygwin/MSYS2) rely on the absence of HANDLE_FLAG_INHERIT to take the
     * WSADuplicateSocket+WSASocket(FROM_PROTOCOL_INFO) fixup path on
     * fork/exec. Inheriting raw socket handles via OBJ_INHERIT bypasses
     * msafd's per-process SOCKET_INFORMATION bookkeeping and surfaces as
     * WSAENOTSOCK in the child. */
    InitializeObjectAttributes (&Object,
                                &DevName,
                                OBJ_CASE_INSENSITIVE,
                                0,
                                0);

    /* Create the Socket as asynchronous. That means we have to block
    ourselves after every call to NtDeviceIoControlFile. This is
    because the kernel doesn't support overlapping synchronous I/O
    requests (made from multiple threads) at this time (Sep 2005) */
    Status = NtCreateFile(&Sock,
                          GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                          &Object,
                          &IOSB,
                          NULL,
                          0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE,
                          FILE_OPEN_IF,
                          0,
                          EABuffer,
                          SizeOfEA);

    HeapFree(GlobalHeap, 0, EABuffer);

    if (!NT_SUCCESS(Status))
    {
        ERR("Failed to open socket. Status 0x%08x\n", Status);
        Status = TranslateNtStatusError(Status);
        goto error;
    }

    /* Save Handle */
    Socket->Handle = (SOCKET)Sock;

    /* Save Group Info */
    if (g != 0)
    {
        GetSocketInformation(Socket,
                             AFD_INFO_GROUP_ID_TYPE,
                             NULL,
                             NULL,
                             &GroupData,
                             NULL,
                             NULL);
        Socket->SharedData->GroupID = GroupData.u.LowPart;
        Socket->SharedData->GroupType = GroupData.u.HighPart;
    }

    /* Get Window Sizes and Save them */
    GetSocketInformation (Socket,
                          AFD_INFO_SEND_WINDOW_SIZE,
                          NULL,
                          &Socket->SharedData->SizeOfSendBuffer,
                          NULL,
                          NULL,
                          NULL);

    GetSocketInformation (Socket,
                          AFD_INFO_RECEIVE_WINDOW_SIZE,
                          NULL,
                          &Socket->SharedData->SizeOfRecvBuffer,
                          NULL,
                          NULL,
                          NULL);
ok:

    /* Save in Process Sockets List */
    EnterCriticalSection(&SocketListLock);
    Socket->NextSocket = SocketListHead;
    SocketListHead = Socket;
    LeaveCriticalSection(&SocketListLock);

    /* Create the Socket Context */
    CreateContext(Socket);

    /* Notify Winsock */
    Upcalls.lpWPUModifyIFSHandle(Socket->ProtocolInfo.dwCatalogEntryId, (SOCKET)Sock, lpErrno);

    /* The helper allocated the transport name for us; AFD has its own copy */
    RtlFreeUnicodeString(&TransportName);

    /* Return Socket Handle */
    TRACE("Success %x\n", Sock);

    return (SOCKET)Sock;

error:
    TRACE("Ending %x\n", Status);

    RtlFreeUnicodeString(&TransportName);

    if( SharedData )
    {
        UnmapViewOfFile(SharedData);
        NtClose(UlongToHandle(lpProtocolInfo->dwServiceFlags3));
    }
    else
    {
        if( Socket && Socket->SharedData )
            HeapFree(GlobalHeap, 0, Socket->SharedData);
    }

    if( Socket )
    {
        DeleteCriticalSection(&Socket->Lock);
        HeapFree(GlobalHeap, 0, Socket);
    }

    if( EABuffer )
        HeapFree(GlobalHeap, 0, EABuffer);

    if( lpErrno )
        *lpErrno = Status;

    return INVALID_SOCKET;
}


static
INT
MsafdDuplicateSocket(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN  SOCKET Handle,
    IN  DWORD dwProcessId,
    OUT LPWSAPROTOCOL_INFOW lpProtocolInfo,
    OUT LPINT lpErrno)
{
    HANDLE hProcess, hSharedData, hDuplicatedSharedData, hDuplicatedHandle;
    PSOCK_SHARED_INFO pSharedData;
    BOOL bDuplicated;

    if (Handle == INVALID_SOCKET)
        return MsafdReturnWithErrno(STATUS_INVALID_PARAMETER, lpErrno, 0, NULL);
    if( !Socket )
    {
        if( lpErrno )
            *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }
    if ( !(hProcess = OpenProcess(PROCESS_DUP_HANDLE, FALSE, dwProcessId)) )
        return MsafdReturnWithErrno(STATUS_INVALID_PARAMETER, lpErrno, 0, NULL);

    /* The first duplicate moves SharedData into a section, for the processes
     * the socket goes to to share.  Once per socket, however many threads
     * duplicate it at once; and calls on other threads may be using the heap
     * block meanwhile, which stays until the socket is freed. */
    EnterCriticalSection(&Socket->Lock);
    if( Socket->SharedDataHandle == INVALID_HANDLE_VALUE )
    {
        ASSERT(Socket->SharedData == Socket->HeapSharedData);

        hSharedData = CreateFileMappingW(INVALID_HANDLE_VALUE,
                                         NULL,
                                         PAGE_READWRITE | SEC_COMMIT,
                                         0,
                                         (sizeof(SOCK_SHARED_INFO) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1),
                                         NULL);
        if (!hSharedData)
        {
            LeaveCriticalSection(&Socket->Lock);
            NtClose(hProcess);
            return MsafdReturnWithErrno(STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL);
        }
        pSharedData = MapViewOfFile(hSharedData,
                                    FILE_MAP_ALL_ACCESS,
                                    0,
                                    0,
                                    sizeof(SOCK_SHARED_INFO));
        if (!pSharedData)
        {
            NtClose(hSharedData);
            LeaveCriticalSection(&Socket->Lock);
            NtClose(hProcess);
            return MsafdReturnWithErrno(STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL);
        }

        RtlCopyMemory(pSharedData, Socket->SharedData, sizeof(SOCK_SHARED_INFO));
        Socket->LocalAddress = &pSharedData->WSLocalAddress;
        Socket->RemoteAddress = &pSharedData->WSRemoteAddress;
        InterlockedExchangePointer((PVOID *)&Socket->SharedData, pSharedData);
        Socket->SharedDataHandle = hSharedData;
    }
    hSharedData = Socket->SharedDataHandle;
    LeaveCriticalSection(&Socket->Lock);

    /* The duplicate takes its helper context from AFD: give AFD the one the
     * socket has now */
    CreateContext(Socket);

    /* Duplicate the handles for the new process */
    bDuplicated = DuplicateHandle(GetCurrentProcess(),
                                  hSharedData,
                                  hProcess,
                                  (LPHANDLE)&hDuplicatedSharedData,
                                  0,
                                  FALSE,
                                  DUPLICATE_SAME_ACCESS);
    if (!bDuplicated)
    {
        NtClose(hProcess);
        return MsafdReturnWithErrno(STATUS_ACCESS_DENIED, lpErrno, 0, NULL);
    }
    bDuplicated = DuplicateHandle(GetCurrentProcess(),
                                  (HANDLE)Socket->Handle,
                                  hProcess,
                                  (LPHANDLE)&hDuplicatedHandle,
                                  0,
                                  FALSE,
                                  DUPLICATE_SAME_ACCESS);
    NtClose(hProcess);
    if( !bDuplicated )
        return MsafdReturnWithErrno(STATUS_ACCESS_DENIED, lpErrno, 0, NULL);


    if (!lpProtocolInfo)
        return MsafdReturnWithErrno(STATUS_ACCESS_VIOLATION, lpErrno, 0, NULL);

    RtlCopyMemory(lpProtocolInfo, &Socket->ProtocolInfo, sizeof(*lpProtocolInfo));

    lpProtocolInfo->iAddressFamily = Socket->SharedData->AddressFamily;
    lpProtocolInfo->iProtocol = Socket->SharedData->Protocol;
    lpProtocolInfo->iSocketType = Socket->SharedData->SocketType;
    lpProtocolInfo->dwServiceFlags3 = HandleToUlong(hDuplicatedSharedData);
    lpProtocolInfo->dwServiceFlags4 = HandleToUlong(hDuplicatedHandle);

    if( lpErrno )
        *lpErrno = NO_ERROR;

    return NO_ERROR;
}

INT
WSPAPI
WSPDuplicateSocket(
    IN  SOCKET Handle,
    IN  DWORD dwProcessId,
    OUT LPWSAPROTOCOL_INFOW lpProtocolInfo,
    OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdDuplicateSocket(Socket, Handle, dwProcessId, lpProtocolInfo, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


INT
TranslateNtStatusError(NTSTATUS Status)
{
    switch (Status)
    {
       case STATUS_CANT_WAIT:
          return WSAEWOULDBLOCK;

       case STATUS_TIMEOUT:
       case STATUS_IO_TIMEOUT:
          return WSAETIMEDOUT;

       case STATUS_SUCCESS:
          return NO_ERROR;

       case STATUS_FILE_CLOSED:
       case STATUS_CONNECTION_RESET:
         return WSAECONNRESET;

       case STATUS_END_OF_FILE:
          return WSAESHUTDOWN;

       case STATUS_PENDING:
          return WSA_IO_PENDING;

       case STATUS_BUFFER_TOO_SMALL:
       case STATUS_BUFFER_OVERFLOW:
          return WSAEMSGSIZE;

       case STATUS_NO_MEMORY:
       case STATUS_INSUFFICIENT_RESOURCES:
          return WSAENOBUFS;

       case STATUS_INVALID_CONNECTION:
          return WSAENOTCONN;

       case STATUS_PROTOCOL_NOT_SUPPORTED:
          return WSAEAFNOSUPPORT;

       case STATUS_INVALID_ADDRESS:
          return WSAEADDRNOTAVAIL;

       case STATUS_REMOTE_NOT_LISTENING:
       case STATUS_REMOTE_DISCONNECT:
       case STATUS_CONNECTION_REFUSED:
          return WSAECONNREFUSED;

       case STATUS_NETWORK_UNREACHABLE:
          return WSAENETUNREACH;

       case STATUS_HOST_UNREACHABLE:
          return WSAEHOSTUNREACH;

       case STATUS_INVALID_PARAMETER:
          return WSAEINVAL;

       case STATUS_CANCELLED:
          return WSA_OPERATION_ABORTED;

       case STATUS_ADDRESS_ALREADY_EXISTS:
          return WSAEADDRINUSE;

       case STATUS_ADDRESS_NOT_ASSOCIATED:
          return WSAEINVAL;

       case STATUS_LOCAL_DISCONNECT:
          return WSAECONNABORTED;

       case STATUS_ACCESS_VIOLATION:
          return WSAEFAULT;

       case STATUS_ACCESS_DENIED:
          return WSAEACCES;

       case STATUS_NOT_IMPLEMENTED:
          return WSAEOPNOTSUPP;

       /* A call racing a closesocket() reaches AFD with the closed handle */
       case STATUS_INVALID_HANDLE:
       case STATUS_OBJECT_TYPE_MISMATCH:
          return WSAENOTSOCK;

       default:
          ERR("MSAFD: Unhandled NTSTATUS value: 0x%x\n", Status);
          return WSAENETDOWN;
    }
}

/*
 * An APC of ours runs when its thread next waits alertably, which can be long
 * after WSACleanup() released this DLL. Nothing can release a reference after
 * the last APC returned, so the DLL stays for good once it queues one.
 */
VOID
MsafdStayLoaded(VOID)
{
    static LONG Pinned;
    HMODULE hModule;

    if (Pinned)
        return;

    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           (LPCWSTR)MsafdStayLoaded,
                           &hModule))
    {
        Pinned = TRUE;
    }
}

VOID
MsafdWaitForAlert(
    _In_ HANDLE hObject)
{
    DWORD Result;

    for (;;)
    {
        Result = WaitForSingleObjectEx(hObject, INFINITE, TRUE);
        if (Result != WAIT_IO_COMPLETION)
            break;
    }
}

/*
 * Gets from AFD the handles of the socket's TDI objects that Flags names
 * (AFD_ADDRESS_HANDLE, AFD_CONNECTION_HANDLE) and the socket does not have
 * yet.  They are what the helper sends its requests on, and the socket's to
 * close.  An object the socket does not have gives no handle.
 */
static
NTSTATUS
MsafdGetTdiHandles(
    _In_ PSOCKET_INFORMATION Socket,
    _In_ ULONG Flags)
{
    IO_STATUS_BLOCK IOSB;
    AFD_TDI_HANDLE_DATA HandleData;
    HANDLE SockEvent;
    NTSTATUS Status;

    if (Socket->TdiAddressHandle)
        Flags &= ~AFD_ADDRESS_HANDLE;
    if (Socket->TdiConnectionHandle)
        Flags &= ~AFD_CONNECTION_HANDLE;
    if (!Flags)
        return STATUS_SUCCESS;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlZeroMemory(&HandleData, sizeof(HandleData));
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_GET_TDI_HANDLES,
                                   &Flags,
                                   sizeof(Flags),
                                   &HandleData,
                                   sizeof(HandleData));
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }
    NtClose(SockEvent);

    if (!NT_SUCCESS(Status))
        return Status;

    if (Flags & AFD_ADDRESS_HANDLE)
        Socket->TdiAddressHandle = HandleData.TdiAddressHandle;
    if (Flags & AFD_CONNECTION_HANDLE)
        Socket->TdiConnectionHandle = HandleData.TdiConnectionHandle;

    return STATUS_SUCCESS;
}

/*
 * A socket that is shared with its duplicates may have been bound or
 * connected through another of them: it gets from AFD the handles of the
 * TDI objects it does not know of yet, and the helper is told of them as it
 * is of a bind or a connect, which sends the options it kept for them.  The
 * caller is about to hand the helper the socket's handles.
 */
static
VOID
MsafdUpdateSharedTdiHandles(
    _In_ PSOCKET_INFORMATION Socket)
{
    ULONG Flags = 0;
    BOOLEAN NewAddress, NewConnection;

    EnterCriticalSection(&Socket->Lock);
    if (Socket->SharedDataHandle == INVALID_HANDLE_VALUE)
    {
        /* Not shared: its own bind and connect gave it its handles */
        LeaveCriticalSection(&Socket->Lock);
        return;
    }

    if (!Socket->TdiAddressHandle)
        Flags |= AFD_ADDRESS_HANDLE;
    if (!Socket->TdiConnectionHandle && Socket->SharedData->SocketType == SOCK_STREAM)
        Flags |= AFD_CONNECTION_HANDLE;
    if (Flags)
        MsafdGetTdiHandles(Socket, Flags);

    NewAddress = (Flags & AFD_ADDRESS_HANDLE) && Socket->TdiAddressHandle;
    NewConnection = (Flags & AFD_CONNECTION_HANDLE) && Socket->TdiConnectionHandle;
    LeaveCriticalSection(&Socket->Lock);

    if (NewAddress && (Socket->HelperEvents & WSH_NOTIFY_BIND))
    {
        Socket->HelperData->WSHNotify(Socket->HelperContext,
                                      Socket->Handle,
                                      Socket->TdiAddressHandle,
                                      Socket->TdiConnectionHandle,
                                      WSH_NOTIFY_BIND);
    }
    if (NewConnection && (Socket->HelperEvents & WSH_NOTIFY_CONNECT))
    {
        Socket->HelperData->WSHNotify(Socket->HelperContext,
                                      Socket->Handle,
                                      Socket->TdiAddressHandle,
                                      Socket->TdiConnectionHandle,
                                      WSH_NOTIFY_CONNECT);
    }
}

/*
 * Gives Socket, a socket WSADuplicateSocket() made, the helper context of
 * the socket it is, which CreateContext() gave AFD.  The helper makes a
 * copy of its own (SOL_INTERNAL/SO_CONTEXT with no context), for the TDI
 * objects Socket has now, and the one WSPSocket() opened is not used.
 */
static
VOID
MsafdImportHelperContext(
    _In_ PSOCKET_INFORMATION Socket)
{
    IO_STATUS_BLOCK IOSB;
    PSOCKET_CONTEXT Context = NULL;
    PVOID HelperData = NULL;
    ULONG Size = 0;
    HANDLE SockEvent;
    NTSTATUS Status;
    INT Errno;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
        return;

    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_GET_CONTEXT_SIZE,
                                   NULL,
                                   0,
                                   &Size,
                                   sizeof(Size));
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }
    if (!NT_SUCCESS(Status) || Size <= sizeof(*Context))
        goto Quit;

    Context = HeapAlloc(GlobalHeap, 0, Size);
    if (!Context)
        goto Quit;
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_GET_CONTEXT,
                                   NULL,
                                   0,
                                   Context,
                                   Size);
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }
    if (!NT_SUCCESS(Status) ||
        !Context->SizeOfHelperData ||
        Context->SizeOfHelperData > Size - sizeof(*Context))
    {
        goto Quit;
    }

    /* The helper gives back the duplicate's context in it */
    HelperData = HeapAlloc(GlobalHeap, 0, max(Context->SizeOfHelperData, sizeof(PVOID)));
    if (!HelperData)
        goto Quit;
    RtlCopyMemory(HelperData, Context + 1, Context->SizeOfHelperData);

    Errno = Socket->HelperData->WSHSetSocketInformation(NULL,
                                                        Socket->Handle,
                                                        Socket->TdiAddressHandle,
                                                        Socket->TdiConnectionHandle,
                                                        SOL_INTERNAL,
                                                        SO_CONTEXT,
                                                        HelperData,
                                                        Context->SizeOfHelperData);
    if (Errno == NO_ERROR)
    {
        if (Socket->HelperEvents & WSH_NOTIFY_CLOSE)
        {
            Socket->HelperData->WSHNotify(Socket->HelperContext,
                                          Socket->Handle,
                                          NULL,
                                          NULL,
                                          WSH_NOTIFY_CLOSE);
        }
        Socket->HelperContext = *(PVOID UNALIGNED *)HelperData;
    }

Quit:
    if (HelperData)
        HeapFree(GlobalHeap, 0, HelperData);
    if (Context)
        HeapFree(GlobalHeap, 0, Context);
    NtClose(SockEvent);
}

/*
 * Gives Socket, which Listener accepted, the options of Listener: an
 * accepted socket has the properties of the listening one.  Those msafd
 * keeps it copies; those the helper keeps the helper gives it, from the
 * listening socket's context (SOL_INTERNAL/SO_CONTEXT), on the TDI objects
 * Socket has now.
 */
static
INT
MsafdInheritListenerOptions(
    _In_ PSOCKET_INFORMATION Listener,
    _In_ PSOCKET_INFORMATION Socket)
{
    PSOCK_SHARED_INFO From = Listener->SharedData, To = Socket->SharedData;
    PVOID HelperContext;
    INT Length = 0;
    INT Errno;

    To->LingerData = From->LingerData;
    To->SendTimeout = From->SendTimeout;
    To->RecvTimeout = From->RecvTimeout;
    To->Broadcast = From->Broadcast;
    To->Debug = From->Debug;
    To->OobInline = From->OobInline;
    To->ReuseAddresses = From->ReuseAddresses;
    To->ExclusiveAddressUse = From->ExclusiveAddressUse;
    To->NonBlocking = From->NonBlocking;

    /* AFD keeps the windows: a size set on the listener is the connection's */
    if (To->SizeOfSendBuffer != From->SizeOfSendBuffer)
    {
        To->SizeOfSendBuffer = From->SizeOfSendBuffer;
        SetSocketInformation(Socket, AFD_INFO_SEND_WINDOW_SIZE, NULL,
                             &To->SizeOfSendBuffer, NULL, NULL, NULL);
    }
    if (To->SizeOfRecvBuffer != From->SizeOfRecvBuffer)
    {
        To->SizeOfRecvBuffer = From->SizeOfRecvBuffer;
        SetSocketInformation(Socket, AFD_INFO_RECEIVE_WINDOW_SIZE, NULL,
                             &To->SizeOfRecvBuffer, NULL, NULL, NULL);
    }

    /* How large the listening socket's helper context is */
    Errno = Listener->HelperData->WSHGetSocketInformation(Listener->HelperContext,
                                                          Listener->Handle,
                                                          Listener->TdiAddressHandle,
                                                          Listener->TdiConnectionHandle,
                                                          SOL_INTERNAL,
                                                          SO_CONTEXT,
                                                          NULL,
                                                          &Length);
    if (Errno != NO_ERROR || Length <= 0)
        return Errno;

    HelperContext = HeapAlloc(GlobalHeap, 0, Length);
    if (!HelperContext)
        return WSAENOBUFS;

    Errno = Listener->HelperData->WSHGetSocketInformation(Listener->HelperContext,
                                                          Listener->Handle,
                                                          Listener->TdiAddressHandle,
                                                          Listener->TdiConnectionHandle,
                                                          SOL_INTERNAL,
                                                          SO_CONTEXT,
                                                          HelperContext,
                                                          &Length);
    if (Errno == NO_ERROR)
    {
        Errno = Socket->HelperData->WSHSetSocketInformation(Socket->HelperContext,
                                                            Socket->Handle,
                                                            Socket->TdiAddressHandle,
                                                            Socket->TdiConnectionHandle,
                                                            SOL_INTERNAL,
                                                            SO_CONTEXT,
                                                            HelperContext,
                                                            Length);
    }

    HeapFree(GlobalHeap, 0, HelperContext);
    return Errno;
}

/*
 * Waits for a blocking (non-overlapped) send or receive whose IOCTL returned
 * STATUS_PENDING, honouring SO_SNDTIMEO/SO_RCVTIMEO. A timeout of 0 (or
 * INFINITE) means wait forever. When the timeout expires the request is
 * cancelled and we still wait for it to complete, so no IRP outlives the
 * caller's buffers or IoStatusBlock. A request that was cancelled because of
 * the timeout completes with STATUS_IO_TIMEOUT (WSAETIMEDOUT); one that
 * finished before the cancel took effect keeps its own status.
 */
NTSTATUS
MsafdWaitForBlockingIo(
    _In_ HANDLE Handle,
    _In_ HANDLE hEvent,
    _In_ PIO_STATUS_BLOCK IoStatusBlock,
    _In_ DWORD TimeoutMs)
{
    IO_STATUS_BLOCK CancelIosb;
    DWORD Start, Elapsed, Result;

    if (TimeoutMs == 0 || TimeoutMs == INFINITE)
    {
        MsafdWaitForAlert(hEvent);
        return IoStatusBlock->Status;
    }

    Start = GetTickCount();
    for (;;)
    {
        Elapsed = GetTickCount() - Start;
        Result = WaitForSingleObjectEx(hEvent,
                                       (Elapsed < TimeoutMs) ? TimeoutMs - Elapsed : 0,
                                       TRUE);
        if (Result == WAIT_IO_COMPLETION)
            continue;
        if (Result != WAIT_TIMEOUT)
            return IoStatusBlock->Status;
        break;
    }

    /* Timed out: cancel this thread's request and wait for it to finish */
    NtCancelIoFile(Handle, &CancelIosb);
    MsafdWaitForAlert(hEvent);

    if (IoStatusBlock->Status == STATUS_CANCELLED)
        return STATUS_IO_TIMEOUT;

    return IoStatusBlock->Status;
}

/*
 * FUNCTION: Closes an open socket
 * ARGUMENTS:
 *     s       = Socket descriptor
 *     lpErrno = Address of buffer for error information
 * RETURNS:
 *     NO_ERROR, or SOCKET_ERROR if the socket could not be closed
 */
INT
WSPAPI
WSPCloseSocket(IN SOCKET Handle,
               OUT LPINT lpErrno)
{
    IO_STATUS_BLOCK IoStatusBlock;
    PSOCKET_INFORMATION Socket = NULL, CurrentSocket;
    NTSTATUS Status;
    HANDLE SockEvent;
    AFD_DISCONNECT_INFO DisconnectInfo;
    SOCKET_STATE OldState;
    LONG LingerWait = -1;
    DWORD References;

    /* Get the Socket Structure associate to this Socket*/
    Socket = GetSocketStructure(Handle);
    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }

    /* Only one closesocket() closes a socket; one racing it fails as if
     * the socket were already gone */
    EnterCriticalSection(&SocketListLock);
    if (Socket->Closing)
    {
        LeaveCriticalSection(&SocketListLock);
        DereferenceSocket(Socket);
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }
    Socket->Closing = TRUE;
    LeaveCriticalSection(&SocketListLock);

    /* HACK: Allow APC to be processed */
    SleepEx(0, TRUE);

    if (Socket->HelperEvents & WSH_NOTIFY_CLOSE)
    {
        Status = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                               Socket->Handle,
                                               Socket->TdiAddressHandle,
                                               Socket->TdiConnectionHandle,
                                               WSH_NOTIFY_CLOSE);

        if (Status)
        {
            ERR("WSHNotify failed. Error 0x%#x\n", Status);
            SockAbandonClose(Socket);
            if (lpErrno) *lpErrno = Status;
            return SOCKET_ERROR;
        }
    }

    /* If a Close is already in Process, give up */
    if (Socket->SharedData->State == SocketClosed)
    {
        WARN("Socket is closing.\n");
        SockAbandonClose(Socket);
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    /* Create the Wait Event */
    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
    {
        ERR("NtCreateEvent failed: 0x%08x\n", Status);
        SockAbandonClose(Socket);
        return SOCKET_ERROR;
    }

    /* Decrement reference count on SharedData */
    References = InterlockedDecrement(&Socket->SharedData->RefCount);
    if (References)
        goto ok;

    /* Set the state to close */
    OldState = Socket->SharedData->State;
    MsafdSetSharedData(Socket, State, SocketClosed);

    /* If SO_LINGER is ON and the Socket is connected, we need to disconnect */
    /* FIXME: Should we do this on Datagram Sockets too? */
    if ((OldState == SocketConnected) && (Socket->SharedData->LingerData.l_onoff))
    {
        ULONG SendsInProgress;
        ULONG SleepWait;

        /* We need to respect the timeout */
        SleepWait = 100;
        LingerWait = Socket->SharedData->LingerData.l_linger * 1000;

        /* Loop until no more sends are pending, within the timeout */
        while (LingerWait)
        {
            /* Find out how many Sends are in Progress */
            if (GetSocketInformation(Socket,
                                     AFD_INFO_SENDS_IN_PROGRESS,
                                     NULL,
                                     &SendsInProgress,
                                     NULL,
                                     NULL,
                                     NULL))
            {
                /* Bail out if anything but NO_ERROR */
                LingerWait = 0;
                break;
            }

            /* Bail out if no more sends are pending */
            if (!SendsInProgress)
            {
                LingerWait = -1;
                break;
            }

            /*
             * We have to execute a sleep, so it's kind of like
             * a block. If the socket is Nonblock, we cannot
             * go on since asynchronous operation is expected
             * and we cannot offer it
             */
            if (Socket->SharedData->NonBlocking)
            {
                WARN("Would block!\n");
                NtClose(SockEvent);
                /* The socket stays open: undo the close so far */
                MsafdSetSharedData(Socket, State, OldState);
                InterlockedIncrement(&Socket->SharedData->RefCount);
                SockAbandonClose(Socket);
                if (lpErrno) *lpErrno = WSAEWOULDBLOCK;
                return SOCKET_ERROR;
            }

            /* Now we can sleep, and decrement the linger wait */
            /*
            * FIXME: It seems Windows does some funky acceleration
            * since the waiting seems to be longer and longer. I
            * don't think this improves performance so much, so we
            * wait a fixed time instead.
            */
            Sleep(SleepWait);
            LingerWait -= SleepWait;
        }
    }

    /*
     * SO_LINGER with a zero timeout, or one that ran out before the sends
     * finished: reset the connection.  Otherwise the close is graceful and
     * closesocket() does not wait for it -- AFD sends whatever is still queued,
     * then the FIN, after the handle is gone (MSDN, closesocket: with l_onoff
     * zero "the close operation completes ... in the background").  Waiting
     * for a graceful disconnect here would block for as long as the peer does
     * not read.
     */
    if (OldState == SocketConnected)
    {
        if (LingerWait == 0)
        {
            DisconnectInfo.Timeout.QuadPart = 0LL;
            DisconnectInfo.DisconnectType = AFD_DISCONNECT_ABORT;

            if (!Socket->SharedData->ReceiveShutdown)
            {
                /* Send IOCTL */
                Status = NtDeviceIoControlFile((HANDLE)Handle,
                                               SockEvent,
                                               NULL,
                                               NULL,
                                               &IoStatusBlock,
                                               IOCTL_AFD_DISCONNECT,
                                               &DisconnectInfo,
                                               sizeof(DisconnectInfo),
                                               NULL,
                                               0);

                /* Wait for return */
                if (Status == STATUS_PENDING)
                {
                    MsafdWaitForAlert(SockEvent);
                    Status = IoStatusBlock.Status;
                }
            }
        }
    }

    /* Cleanup Time! */
    Socket->HelperContext = NULL;
    MsafdSetSharedData(Socket, AsyncDisabledEvents, -1);
    NtClose(Socket->TdiAddressHandle);
    Socket->TdiAddressHandle = NULL;
    NtClose(Socket->TdiConnectionHandle);
    Socket->TdiConnectionHandle = NULL;
ok:
    EnterCriticalSection(&SocketListLock);
    if (SocketListHead == Socket)
    {
        SocketListHead = SocketListHead->NextSocket;
    }
    else
    {
        CurrentSocket = SocketListHead;
        while (CurrentSocket->NextSocket)
        {
            if (CurrentSocket->NextSocket == Socket)
            {
                CurrentSocket->NextSocket = CurrentSocket->NextSocket->NextSocket;
                break;
            }

            CurrentSocket = CurrentSocket->NextSocket;
        }
    }
    LeaveCriticalSection(&SocketListLock);

    /* Close the handle.  Calls still in progress on other threads keep the
     * socket structure, not the handle: from here on they fail on it, and
     * new lookups no longer find the socket. */
    NtClose((HANDLE)Handle);
    NtClose(SockEvent);

    /* Drop the list's reference and ours; the last call still using the
     * socket frees it */
    DereferenceSocket(Socket);
    DereferenceSocket(Socket);
    return MsafdReturnWithErrno(Status, lpErrno, 0, NULL);
}


/*
 * FUNCTION: Associates a local address with a socket
 * ARGUMENTS:
 *     s       = Socket descriptor
 *     name    = Pointer to local address
 *     namelen = Length of name
 *     lpErrno = Address of buffer for error information
 * RETURNS:
 *     0, or SOCKET_ERROR if the socket could not be bound
 */
static
INT
MsafdBind(
    _In_opt_ PSOCKET_INFORMATION Socket,
    SOCKET Handle,
        const struct sockaddr *SocketAddress,
        int SocketAddressLength,
        LPINT lpErrno)
{
    IO_STATUS_BLOCK         IOSB;
    PAFD_BIND_DATA          BindData;
    NTSTATUS                Status;
    SOCKADDR_INFO           SocketInfo;
    HANDLE                  SockEvent;
    ULONG connectSize;
    SOCKADDR_STORAGE LocalAddress;

    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }
    if (Socket->SharedData->State != SocketOpen)
    {
       if (lpErrno) *lpErrno = WSAEINVAL;
       return SOCKET_ERROR;
    }
    /* The TDI endpoint always carries a complete sun_path. A Winsock bind
     * may supply just the family (an unnamed socket) or a short pathname. */
    if (Socket->SharedData->AddressFamily == AF_UNIX)
    {
        if (!SocketAddress || SocketAddressLength < (INT)sizeof(ADDRESS_FAMILY) ||
            SocketAddressLength > Socket->SharedData->SizeOfLocalAddress ||
            Socket->SharedData->SizeOfLocalAddress > (INT)sizeof(LocalAddress) ||
            SocketAddress->sa_family != AF_UNIX)
        {
            if (lpErrno) *lpErrno = WSAEINVAL;
            return SOCKET_ERROR;
        }
        RtlZeroMemory(&LocalAddress, sizeof(LocalAddress));
        RtlCopyMemory(&LocalAddress, SocketAddress, SocketAddressLength);
        SocketAddress = (const struct sockaddr *)&LocalAddress;
        SocketAddressLength = Socket->SharedData->SizeOfLocalAddress;
    }
    if (!SocketAddress || SocketAddressLength < Socket->SharedData->SizeOfLocalAddress)
    {
        if (lpErrno) *lpErrno = WSAEINVAL;
        return SOCKET_ERROR;
    }

    /* Get Address Information */
    Socket->HelperData->WSHGetSockaddrType ((PSOCKADDR)SocketAddress,
                                            SocketAddressLength,
                                            &SocketInfo);

    if (SocketInfo.AddressInfo == SockaddrAddressInfoBroadcast && !Socket->SharedData->Broadcast)
    {
       if (lpErrno) *lpErrno = WSAEADDRNOTAVAIL;
       return SOCKET_ERROR;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if (!NT_SUCCESS(Status))
    {
        return SOCKET_ERROR;
    }

    connectSize = FIELD_OFFSET(AFD_BIND_DATA, Address.Address[SocketAddressLength]);

    /* See below */
    BindData = HeapAlloc(GlobalHeap, 0, connectSize);
    if (!BindData)
    {
        return MsafdReturnWithErrno(STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL);
    }

    /* Set up Address in TDI Format */
    BindData->Address.TAAddressCount = 1;
    BindData->Address.Address[0].AddressLength = (USHORT)(SocketAddressLength - sizeof(SocketAddress->sa_family));
    BindData->Address.Address[0].AddressType = SocketAddress->sa_family;
    RtlCopyMemory (BindData->Address.Address[0].Address,
                   SocketAddress->sa_data,
                   SocketAddressLength - sizeof(SocketAddress->sa_family));

    /* Set the Share Type */
    if (Socket->SharedData->ExclusiveAddressUse)
    {
        BindData->ShareType = AFD_SHARE_EXCLUSIVE;
    }
    else if (SocketInfo.EndpointInfo == SockaddrEndpointInfoWildcard)
    {
        BindData->ShareType = AFD_SHARE_WILDCARD;
    }
    else if (Socket->SharedData->ReuseAddresses)
    {
        BindData->ShareType = AFD_SHARE_REUSE;
    }
    else
    {
        BindData->ShareType = AFD_SHARE_UNIQUE;
    }

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_BIND,
                                   BindData,
                                   connectSize,
                                   BindData,
                                   connectSize);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    NtClose( SockEvent );
    HeapFree(GlobalHeap, 0, BindData);

    MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(Status));
    if (Status != STATUS_SUCCESS)
        return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );

    /* Set up Socket Data */
    MsafdSetSharedData(Socket, State, SocketBound);
    Socket->TdiAddressHandle = (HANDLE)IOSB.Information;

    if (Socket->HelperEvents & WSH_NOTIFY_BIND)
    {
        Status = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                               Socket->Handle,
                                               Socket->TdiAddressHandle,
                                               Socket->TdiConnectionHandle,
                                               WSH_NOTIFY_BIND);

        if (Status)
        {
            if (lpErrno) *lpErrno = Status;
            return SOCKET_ERROR;
        }
    }

    return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );
}

INT
WSPAPI
WSPBind(SOCKET Handle,
        const struct sockaddr *SocketAddress,
        int SocketAddressLength,
        LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdBind(Socket, Handle, SocketAddress, SocketAddressLength, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


static
int
MsafdListen(
    _In_opt_ PSOCKET_INFORMATION Socket,
    SOCKET Handle,
          int Backlog,
          LPINT lpErrno)
{
    IO_STATUS_BLOCK         IOSB;
    AFD_LISTEN_DATA         ListenData;
    HANDLE                  SockEvent;
    NTSTATUS                Status;

    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }

    if (Socket->SharedData->Listening)
        return NO_ERROR;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
        return SOCKET_ERROR;

    /* Set Up Listen Structure */
    ListenData.UseSAN = FALSE;
    ListenData.UseDelayedAcceptance = Socket->SharedData->UseDelayedAcceptance;
    ListenData.Backlog = Backlog;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_START_LISTEN,
                                   &ListenData,
                                   sizeof(ListenData),
                                   NULL,
                                   0);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    NtClose( SockEvent );

    MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(Status));
    if (Status != STATUS_SUCCESS)
       return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );

    /* Set to Listening */
    MsafdSetSharedData(Socket, Listening, TRUE);

    if (Socket->HelperEvents & WSH_NOTIFY_LISTEN)
    {
        Status = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                               Socket->Handle,
                                               Socket->TdiAddressHandle,
                                               Socket->TdiConnectionHandle,
                                               WSH_NOTIFY_LISTEN);

        if (Status)
        {
           if (lpErrno) *lpErrno = Status;
           return SOCKET_ERROR;
        }
    }

    return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );
}

int
WSPAPI
WSPListen(SOCKET Handle,
          int Backlog,
          LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    int Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdListen(Socket, Handle, Backlog, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}



int
WSPAPI
WSPSelect(IN int nfds,
          IN OUT fd_set *readfds OPTIONAL,
          IN OUT fd_set *writefds OPTIONAL,
          IN OUT fd_set *exceptfds OPTIONAL,
          IN const struct timeval *timeout OPTIONAL,
          OUT LPINT lpErrno)
{
    IO_STATUS_BLOCK     IOSB;
    PAFD_POLL_INFO      PollInfo;
    NTSTATUS            Status;
    ULONG               HandleCount;
    ULONG               PollBufferSize;
    PVOID               PollBuffer;
    ULONG               i, j = 0, x;
    HANDLE              SockEvent;
    LARGE_INTEGER       Timeout;
    PSOCKET_INFORMATION Socket;
    SOCKET              Handle;
    ULONG               Events;
    fd_set              selectfds;

    /* Find out how many sockets we have, and how large the buffer needs
     * to be */
    FD_ZERO(&selectfds);
    if (readfds != NULL)
    {
        for (i = 0; i < readfds->fd_count; i++)
        {
            FD_SET(readfds->fd_array[i], &selectfds);
        }
    }
    if (writefds != NULL)
    {
        for (i = 0; i < writefds->fd_count; i++)
        {
            FD_SET(writefds->fd_array[i], &selectfds);
        }
    }
    if (exceptfds != NULL)
    {
        for (i = 0; i < exceptfds->fd_count; i++)
        {
            FD_SET(exceptfds->fd_array[i], &selectfds);
        }
    }

    HandleCount = selectfds.fd_count;

    if ( HandleCount == 0 )
    {
        WARN("No handles! Returning SOCKET_ERROR\n", HandleCount);
        if (lpErrno) *lpErrno = WSAEINVAL;
        return SOCKET_ERROR;
    }

    PollBufferSize = sizeof(*PollInfo) + ((HandleCount - 1) * sizeof(AFD_HANDLE));

    TRACE("HandleCount: %u BufferSize: %u\n", HandleCount, PollBufferSize);

    /* Convert Timeout to NT Format */
    if (timeout == NULL)
    {
        Timeout.u.LowPart = -1;
        Timeout.u.HighPart = 0x7FFFFFFF;
        TRACE("Infinite timeout\n");
    }
    else
    {
        Timeout = RtlEnlargedIntegerMultiply
            ((timeout->tv_sec * 1000) + (timeout->tv_usec / 1000), -10000);
        /* Negative timeouts are illegal.  Since the kernel represents an
         * incremental timeout as a negative number, we check for a positive
         * result.
         */
        if (Timeout.QuadPart > 0)
        {
            if (lpErrno) *lpErrno = WSAEINVAL;
            return SOCKET_ERROR;
        }
        TRACE("Timeout: Orig %d.%06d kernel %d\n",
                     timeout->tv_sec, timeout->tv_usec,
                     Timeout.u.LowPart);
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if(!NT_SUCCESS(Status))
    {
        if (lpErrno)
            *lpErrno = WSAEFAULT;

        ERR("NtCreateEvent failed, 0x%08x\n", Status);
        return SOCKET_ERROR;
    }

    /* Allocate */
    PollBuffer = HeapAlloc(GlobalHeap, 0, PollBufferSize);

    if (!PollBuffer)
    {
        if (lpErrno)
            *lpErrno = WSAEFAULT;
        NtClose(SockEvent);
        return SOCKET_ERROR;
    }

    PollInfo = (PAFD_POLL_INFO)PollBuffer;

    RtlZeroMemory( PollInfo, PollBufferSize );

    /* Number of handles for AFD to Check */
    PollInfo->Exclusive = FALSE;
    PollInfo->Timeout = Timeout;

    for (i = 0; i < selectfds.fd_count; i++)
    {
        PollInfo->Handles[i].Handle = selectfds.fd_array[i];
    }
    if (readfds != NULL) {
        for (i = 0; i < readfds->fd_count; i++)
        {
            for (j = 0; j < HandleCount; j++)
            {
                if (PollInfo->Handles[j].Handle == readfds->fd_array[i])
                    break;
            }
            if (j >= HandleCount)
            {
                ERR("Error while counting readfds %ld > %ld\n", j, HandleCount);
                if (lpErrno) *lpErrno = WSAEFAULT;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            Socket = GetSocketStructure(readfds->fd_array[i]);
            if (!Socket)
            {
                ERR("Invalid socket handle provided in readfds %d\n", readfds->fd_array[i]);
                if (lpErrno) *lpErrno = WSAENOTSOCK;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            PollInfo->Handles[j].Events |= AFD_EVENT_RECEIVE |
                                           AFD_EVENT_DISCONNECT |
                                           AFD_EVENT_ABORT |
                                           AFD_EVENT_CLOSE |
                                           AFD_EVENT_ACCEPT;
            //if (Socket->SharedData->OobInline != 0)
            //    PollInfo->Handles[j].Events |= AFD_EVENT_OOB_RECEIVE;
            DereferenceSocket(Socket);
        }
    }
    if (writefds != NULL)
    {
        for (i = 0; i < writefds->fd_count; i++)
        {
            for (j = 0; j < HandleCount; j++)
            {
                if (PollInfo->Handles[j].Handle == writefds->fd_array[i])
                    break;
            }
            if (j >= HandleCount)
            {
                ERR("Error while counting writefds %ld > %ld\n", j, HandleCount);
                if (lpErrno) *lpErrno = WSAEFAULT;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            Socket = GetSocketStructure(writefds->fd_array[i]);
            if (!Socket)
            {
                ERR("Invalid socket handle provided in writefds %d\n", writefds->fd_array[i]);
                if (lpErrno) *lpErrno = WSAENOTSOCK;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            PollInfo->Handles[j].Handle = writefds->fd_array[i];
            if (Socket->SharedData->NonBlocking != 0)
            {
                if (Socket->SharedData->State == SocketConnected)
                    PollInfo->Handles[j].Events |= AFD_EVENT_SEND;
                else
                    PollInfo->Handles[j].Events |= AFD_EVENT_CONNECT;
            }
            else
            {
                PollInfo->Handles[j].Events |= AFD_EVENT_SEND;
            }
            DereferenceSocket(Socket);
        }
    }
    if (exceptfds != NULL)
    {
        for (i = 0; i < exceptfds->fd_count; i++)
        {
            for (j = 0; j < HandleCount; j++)
            {
                if (PollInfo->Handles[j].Handle == exceptfds->fd_array[i])
                    break;
            }
            if (j > HandleCount)
            {
                ERR("Error while counting exceptfds %ld > %ld\n", j, HandleCount);
                if (lpErrno) *lpErrno = WSAEFAULT;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            Socket = GetSocketStructure(exceptfds->fd_array[i]);
            if (!Socket)
            {
                TRACE("Invalid socket handle provided in exceptfds %d\n", exceptfds->fd_array[i]);
                if (lpErrno) *lpErrno = WSAENOTSOCK;
                HeapFree(GlobalHeap, 0, PollBuffer);
                NtClose(SockEvent);
                return SOCKET_ERROR;
            }
            PollInfo->Handles[j].Handle = exceptfds->fd_array[i];
            if (Socket->SharedData->OobInline == 0)
                PollInfo->Handles[j].Events |= AFD_EVENT_OOB_RECEIVE;
            if (Socket->SharedData->NonBlocking != 0)
                PollInfo->Handles[j].Events |= AFD_EVENT_CONNECT_FAIL;
            DereferenceSocket(Socket);
        }
    }

    PollInfo->HandleCount = HandleCount;
    PollBufferSize = FIELD_OFFSET(AFD_POLL_INFO, Handles) + PollInfo->HandleCount * sizeof(AFD_HANDLE);

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)PollInfo->Handles[0].Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_SELECT,
                                   PollInfo,
                                   PollBufferSize,
                                   PollInfo,
                                   PollBufferSize);

    TRACE("DeviceIoControlFile => %x\n", Status);

    /* Wait for Completion */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    /* Clear the Structures */
    if( readfds )
        FD_ZERO(readfds);
    if( writefds )
        FD_ZERO(writefds);
    if( exceptfds )
        FD_ZERO(exceptfds);

    /* Loop through return structure */
    HandleCount = PollInfo->HandleCount;

    /* Return in FDSET Format */
    for (i = 0; i < HandleCount; i++)
    {
        Events = PollInfo->Handles[i].Events;
        Handle = PollInfo->Handles[i].Handle;
        if (!Events)
            continue;
        Socket = GetSocketStructure(Handle);
        if (!Socket)
        {
            /* Another thread closed it while we waited.  AFD completes the
             * select for that, reporting the local close, and like on Windows
             * the closed socket selects as readable. */
            TRACE("Socket %x closed during select\n", Handle);
            if (readfds && (Events & AFD_EVENT_CLOSE))
                FD_SET(Handle, readfds);
            continue;
        }
        for(x = 1; x; x<<=1)
        {
            switch (Events & x)
            {
                case AFD_EVENT_RECEIVE:
                case AFD_EVENT_DISCONNECT:
                case AFD_EVENT_ABORT:
                case AFD_EVENT_ACCEPT:
                case AFD_EVENT_CLOSE:
                    TRACE("Event %x on handle %x\n",
                        Events,
                        Handle);
                    if ((Events & x) == AFD_EVENT_DISCONNECT || (Events & x) == AFD_EVENT_CLOSE)
                        MsafdSetSharedData(Socket, SocketLastError, WSAECONNRESET);
                    if ((Events & x) == AFD_EVENT_ABORT)
                        MsafdSetSharedData(Socket, SocketLastError, WSAECONNABORTED);
                    if( readfds )
                        FD_SET(Handle, readfds);
                    break;
                case AFD_EVENT_SEND:
                    TRACE("Event %x on handle %x\n",
                        Events,
                        Handle);
                    if (Socket->SharedData->NonBlocking != 0 &&
                        Socket->SharedData->State != SocketConnected)
                    {
                        INT updErr = 0;
                        MsafdUpdateConnectionContext(Handle, &updErr);
                    }
                    if (writefds &&
                        (Socket->SharedData->NonBlocking == 0 ||
                         Socket->SharedData->State == SocketConnected))
                    {
                        FD_SET(Handle, writefds);
                    }
                    break;
                case AFD_EVENT_CONNECT:
                    TRACE("Event %x on handle %x\n",
                        Events,
                        Handle);
                    /* Non-alertable waits (cygwin/msys2 select via WSAEventSelect)
                     * never run the connect-completion APC, so SharedData->State
                     * stays SocketBound. Pull the kernel state now so the next
                     * WSPGetPeerName / WSPSendTo / SO_UPDATE_CONNECT_CONTEXT
                     * sees SocketConnected. */
                    {
                        INT updErr = 0;
                        MsafdUpdateConnectionContext(Handle, &updErr);
                    }
                    if( writefds &&
                        Socket->SharedData->NonBlocking != 0 &&
                        Socket->SharedData->State == SocketConnected )
                    {
                        FD_SET(Handle, writefds);
                    }
                    break;
                case AFD_EVENT_OOB_RECEIVE:
                    TRACE("Event %x on handle %x\n",
                        Events,
                        Handle);
                    if( readfds && Socket->SharedData->OobInline != 0 )
                        FD_SET(Handle, readfds);
                    if( exceptfds && Socket->SharedData->OobInline == 0 )
                        FD_SET(Handle, exceptfds);
                    break;
                case AFD_EVENT_CONNECT_FAIL:
                    TRACE("Event %x on handle %x\n",
                        Events,
                        Handle);
                    if( exceptfds && Socket->SharedData->NonBlocking != 0 )
                        FD_SET(Handle, exceptfds);
                    break;
            }
        }
        DereferenceSocket(Socket);
    }

    HeapFree( GlobalHeap, 0, PollBuffer );
    NtClose( SockEvent );

    if( lpErrno )
    {
        switch( IOSB.Status )
        {
            case STATUS_SUCCESS:
            case STATUS_TIMEOUT:
                *lpErrno = 0;
                break;
            default:
                *lpErrno = WSAEINVAL;
                break;
        }
        TRACE("*lpErrno = %x\n", *lpErrno);
    }

    HandleCount = (readfds ? readfds->fd_count : 0) +
                  (writefds && writefds != readfds ? writefds->fd_count : 0) +
                  (exceptfds && exceptfds != readfds && exceptfds != writefds ? exceptfds->fd_count : 0);

    TRACE("%d events\n", HandleCount);

    return HandleCount;
}

DWORD
GetCurrentTimeInSeconds(VOID)
{
    SYSTEMTIME st1970 = { 1970, 1, 0, 1, 0, 0, 0, 0 };
    union
    {
        FILETIME ft;
        ULONGLONG ll;
    } u1970, Time;

    GetSystemTimeAsFileTime(&Time.ft);
    SystemTimeToFileTime(&st1970, &u1970.ft);
    return (DWORD)((Time.ll - u1970.ll) / 10000000ULL);
}

static
INT
MsafdGetSockName(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN SOCKET Handle,
    OUT LPSOCKADDR Name,
    IN OUT LPINT NameLength,
    OUT LPINT lpErrno);

static
SOCKET
MsafdAccept(
    _In_opt_ PSOCKET_INFORMATION Socket,
    _In_ SOCKET Handle,
    _Out_writes_bytes_to_opt_(*addrlen, *addrlen) struct sockaddr FAR *SocketAddress,
    _Inout_opt_ LPINT SocketAddressLength,
    _In_opt_ LPCONDITIONPROC lpfnCondition,
    _In_opt_ DWORD_PTR dwCallbackData,
    _Out_ LPINT lpErrno)
{
    IO_STATUS_BLOCK             IOSB;
    PAFD_RECEIVED_ACCEPT_DATA   ListenReceiveData;
    AFD_ACCEPT_DATA             AcceptData;
    AFD_DEFER_ACCEPT_DATA       DeferData;
    AFD_PENDING_ACCEPT_DATA     PendingAcceptData;
    NTSTATUS                    Status;
    struct fd_set               ReadSet;
    struct timeval              Timeout;
    PVOID                       PendingData = NULL;
    ULONG                       PendingDataLength = 0;
    PVOID                       CalleeDataBuffer = NULL;
    WSABUF                      CallerData, CalleeID, CallerID, CalleeData;
    SOCKADDR_STORAGE            CalleeAddress;
    INT                         CalleeAddressLength;
    INT                         CallerAddressLength;
    GROUP                       GroupID = 0;
    ULONG                       CallBack;
    SOCKET                      AcceptSocket;
    PSOCKET_INFORMATION         AcceptSocketInfo;
    ULONG                       ReceiveLength;
    INT                         Errno;
    union
    {
        AFD_RECEIVED_ACCEPT_DATA Data;
        UCHAR Bytes[sizeof(AFD_RECEIVED_ACCEPT_DATA) + sizeof(SOCKADDR_STORAGE)];
    }                           ReceiveBuffer;
    HANDLE                      SockEvent;

    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }
    if (!Socket->SharedData->Listening)
    {
       if (lpErrno) *lpErrno = WSAEINVAL;
       return SOCKET_ERROR;
    }
    if ((SocketAddress && !SocketAddressLength) ||
        (SocketAddressLength && !SocketAddress) ||
        (SocketAddressLength && *SocketAddressLength < Socket->HelperData->MinWSAddressLength))
    {
       if (lpErrno) *lpErrno = WSAEFAULT;
       return INVALID_SOCKET;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
    {
        return SOCKET_ERROR;
    }

    /* The answer holds the remote address, which is a TDI address of the
     * socket's family.  It is a socket address past its TDI header. */
    ListenReceiveData = &ReceiveBuffer.Data;
    ReceiveLength = FIELD_OFFSET(AFD_RECEIVED_ACCEPT_DATA, Address) +
                    Socket->HelperData->MaxTDIAddressLength;
    ASSERT(ReceiveLength <= sizeof(ReceiveBuffer));

    /* If this is non-blocking, make sure there's something for us to accept */
    if (Socket->SharedData->NonBlocking)
    {
        FD_ZERO(&ReadSet);
        FD_SET(Socket->Handle, &ReadSet);
        Timeout.tv_sec=0;
        Timeout.tv_usec=0;

        if (WSPSelect(0, &ReadSet, NULL, NULL, &Timeout, lpErrno) == SOCKET_ERROR)
        {
            NtClose(SockEvent);
            return SOCKET_ERROR;
        }

        /* An empty set can still contain the old handle in fd_array[0]. */
        if (ReadSet.fd_count == 0)
        {
            NtClose(SockEvent);
            if (lpErrno) *lpErrno = WSAEWOULDBLOCK;
            return SOCKET_ERROR;
        }
    }

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_WAIT_FOR_LISTEN,
                                   NULL,
                                   0,
                                   ListenReceiveData,
                                   ReceiveLength);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    if (!NT_SUCCESS(Status))
    {
        NtClose( SockEvent );
        return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
    }

    CallerAddressLength = FIELD_OFFSET(SOCKADDR, sa_data) +
                          ListenReceiveData->Address.Address[0].AddressLength;
    ASSERT(CallerAddressLength <= Socket->HelperData->MaxWSAddressLength);

    if (lpfnCondition != NULL)
    {
        if ((Socket->SharedData->ServiceFlags1 & XP1_CONNECT_DATA) != 0)
        {
            /* Find out how much data is pending */
            PendingAcceptData.SequenceNumber = ListenReceiveData->SequenceNumber;
            PendingAcceptData.ReturnSize = TRUE;

            /* Send IOCTL */
            Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                           SockEvent,
                                           NULL,
                                           NULL,
                                           &IOSB,
                                           IOCTL_AFD_GET_PENDING_CONNECT_DATA,
                                           &PendingAcceptData,
                                           sizeof(PendingAcceptData),
                                           &PendingAcceptData,
                                           sizeof(PendingAcceptData));

            /* Wait for return */
            if (Status == STATUS_PENDING)
            {
                MsafdWaitForAlert(SockEvent);
                Status = IOSB.Status;
            }

            if (!NT_SUCCESS(Status))
            {
                NtClose( SockEvent );
                return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
            }

            /* How much data to allocate */
            PendingDataLength = IOSB.Information;

            if (PendingDataLength)
            {
                /* Allocate needed space */
                PendingData = HeapAlloc(GlobalHeap, 0, PendingDataLength);
                if (!PendingData)
                {
                    NtClose( SockEvent );
                    return MsafdReturnWithErrno( STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL );
                }

                /* We want the data now */
                PendingAcceptData.ReturnSize = FALSE;

                /* Send IOCTL */
                Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                               SockEvent,
                                               NULL,
                                               NULL,
                                               &IOSB,
                                               IOCTL_AFD_GET_PENDING_CONNECT_DATA,
                                               &PendingAcceptData,
                                               sizeof(PendingAcceptData),
                                               PendingData,
                                               PendingDataLength);

                /* Wait for return */
                if (Status == STATUS_PENDING)
                {
                    MsafdWaitForAlert(SockEvent);
                    Status = IOSB.Status;
                }

                if (!NT_SUCCESS(Status))
                {
                    HeapFree(GlobalHeap, 0, PendingData);
                    NtClose( SockEvent );
                    return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
                }
            }
        }

        if ((Socket->SharedData->ServiceFlags1 & XP1_QOS_SUPPORTED) != 0)
        {
            /* I don't support this yet */
        }

        /* Build Callee ID: the local address of the connection, which is
         * the one the listener is bound to.  AFD holds it (bind() keeps no
         * copy in Socket->LocalAddress). */
        ASSERT(Socket->SharedData->SizeOfLocalAddress <= sizeof(CalleeAddress));
        CalleeAddressLength = sizeof(CalleeAddress);
        if (MsafdGetSockName(Socket, Handle, (LPSOCKADDR)&CalleeAddress,
                             &CalleeAddressLength, lpErrno) == SOCKET_ERROR)
        {
            if (PendingData)
                HeapFree(GlobalHeap, 0, PendingData);
            NtClose(SockEvent);
            return SOCKET_ERROR;
        }
        CalleeID.buf = (PVOID)&CalleeAddress;
        CalleeID.len = CalleeAddressLength;

        /* Build Caller ID: the remote address in SOCKADDR format */
        CallerID.buf = (PVOID)&ListenReceiveData->Address.Address[0].AddressType;
        CallerID.len = CallerAddressLength;

        /* Build Caller Data */
        CallerData.buf = PendingData;
        CallerData.len = PendingDataLength;

        /* Check if socket supports Conditional Accept */
        if (Socket->SharedData->UseDelayedAcceptance != 0)
        {
            /* Allocate Buffer for Callee Data */
            CalleeDataBuffer = HeapAlloc(GlobalHeap, 0, 4096);
            if (!CalleeDataBuffer) {
                if (PendingData)
                    HeapFree(GlobalHeap, 0, PendingData);
                NtClose( SockEvent );
                return MsafdReturnWithErrno( STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL );
            }
            CalleeData.buf = CalleeDataBuffer;
            CalleeData.len = 4096;
        }
        else
        {
            /* Nothing */
            CalleeData.buf = 0;
            CalleeData.len = 0;
        }

        /* Call the Condition Function */
        CallBack = (lpfnCondition)(&CallerID,
                                   CallerData.buf == NULL ? NULL : &CallerData,
                                   NULL,
                                   NULL,
                                   &CalleeID,
                                   CalleeData.buf == NULL ? NULL : &CalleeData,
                                   &GroupID,
                                   dwCallbackData);

        if (((CallBack == CF_ACCEPT) && GroupID) != 0)
        {
            /* TBD: Check for Validity */
        }

        if (CallBack == CF_ACCEPT)
        {
            if ((Socket->SharedData->ServiceFlags1 & XP1_QOS_SUPPORTED) != 0)
            {
                /* I don't support this yet */
            }
            if (CalleeData.buf)
            {
                // SockSetConnectData Sockets(SocketID), IOCTL_AFD_SET_CONNECT_DATA, CalleeData.Buffer, CalleeData.BuffSize, 0
            }
        }

        /* The condition function is done with the connect data */
        if (PendingData)
            HeapFree(GlobalHeap, 0, PendingData);
        if (CalleeDataBuffer)
            HeapFree(GlobalHeap, 0, CalleeDataBuffer);

        if (CallBack != CF_ACCEPT)
        {
            /* Callback rejected. Build Defer Structure */
            DeferData.SequenceNumber = ListenReceiveData->SequenceNumber;
            DeferData.RejectConnection = (CallBack == CF_REJECT);

            /* Send IOCTL */
            Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                           SockEvent,
                                           NULL,
                                           NULL,
                                           &IOSB,
                                           IOCTL_AFD_DEFER_ACCEPT,
                                           &DeferData,
                                           sizeof(DeferData),
                                           NULL,
                                           0);

            /* Wait for return */
            if (Status == STATUS_PENDING)
            {
                MsafdWaitForAlert(SockEvent);
                Status = IOSB.Status;
            }

            NtClose( SockEvent );

            if (!NT_SUCCESS(Status))
            {
                return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
            }

            /* A deferred connection is still queued, for the next accept */
            if (lpErrno) *lpErrno = (CallBack == CF_REJECT) ? WSAECONNREFUSED : WSATRY_AGAIN;
            return SOCKET_ERROR;
        }
    }

    /* Create a new Socket */
    AcceptSocket = WSPSocket (Socket->SharedData->AddressFamily,
                              Socket->SharedData->SocketType,
                              Socket->SharedData->Protocol,
                              &Socket->ProtocolInfo,
                              GroupID,
                              Socket->SharedData->CreateFlags,
                              lpErrno);
    if (AcceptSocket == INVALID_SOCKET)
    {
        NtClose(SockEvent);
        return SOCKET_ERROR;
    }

    /* Set up the Accept Structure */
    AcceptData.ListenHandle = (HANDLE)AcceptSocket;
    AcceptData.SequenceNumber = ListenReceiveData->SequenceNumber;

    /* Send IOCTL to Accept */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_ACCEPT,
                                   &AcceptData,
                                   sizeof(AcceptData),
                                   NULL,
                                   0);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(Status));
    if (!NT_SUCCESS(Status))
    {
        NtClose(SockEvent);
        WSPCloseSocket( AcceptSocket, lpErrno );
        return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
    }

    AcceptSocketInfo = GetSocketStructure(AcceptSocket);
    if (!AcceptSocketInfo)
    {
        NtClose(SockEvent);
        WSPCloseSocket( AcceptSocket, lpErrno );
        return MsafdReturnWithErrno( STATUS_PROTOCOL_NOT_SUPPORTED, lpErrno, 0, NULL );
    }

    MsafdSetSharedData(AcceptSocketInfo, State, SocketConnected);
    MsafdSetSharedData(AcceptSocketInfo, ConnectTime, GetCurrentTimeInSeconds());

    /* The handles of the accepted socket's own TDI objects, for its helper.
     * Without them the helper keeps the socket's options until it has them. */
    MsafdGetTdiHandles(AcceptSocketInfo, AFD_ADDRESS_HANDLE | AFD_CONNECTION_HANDLE);

    /* It has the listening socket's options, set on those objects */
    Errno = MsafdInheritListenerOptions(Socket, AcceptSocketInfo);
    if (Errno != NO_ERROR)
    {
        INT CloseErrno;

        NtClose(SockEvent);
        DereferenceSocket(AcceptSocketInfo);
        WSPCloseSocket(AcceptSocket, &CloseErrno);
        if (lpErrno) *lpErrno = Errno;
        return SOCKET_ERROR;
    }

    /* Return Address in SOCKADDR FORMAT, as much of it as there is room for */
    if( SocketAddress )
    {
        if (*SocketAddressLength > CallerAddressLength)
            *SocketAddressLength = CallerAddressLength;
        RtlCopyMemory (SocketAddress,
                       &ListenReceiveData->Address.Address[0].AddressType,
                       *SocketAddressLength);
    }

    NtClose( SockEvent );

    /* Re-enable Async Event */
    SockReenableAsyncSelectEvent(Socket, FD_ACCEPT);

    TRACE("Socket %x\n", AcceptSocket);

    /* The helper hears of the accept on the accepted socket: it is that
     * socket's context that is now connected, with these handles */
    if (Status == STATUS_SUCCESS && (AcceptSocketInfo->HelperEvents & WSH_NOTIFY_ACCEPT))
    {
        Status = AcceptSocketInfo->HelperData->WSHNotify(AcceptSocketInfo->HelperContext,
                                                         AcceptSocketInfo->Handle,
                                                         AcceptSocketInfo->TdiAddressHandle,
                                                         AcceptSocketInfo->TdiConnectionHandle,
                                                         WSH_NOTIFY_ACCEPT);

        /* The accept fails: the socket it made, and the connection AFD gave
         * that socket, go */
        if (Status)
        {
            INT CloseErrno;

            DereferenceSocket(AcceptSocketInfo);
            WSPCloseSocket(AcceptSocket, &CloseErrno);
            if (lpErrno) *lpErrno = Status;
            return SOCKET_ERROR;
        }
    }
    DereferenceSocket(AcceptSocketInfo);

    if (lpErrno) *lpErrno = NO_ERROR;

    /* Return Socket */
    return AcceptSocket;
}

_Must_inspect_result_
SOCKET
WSPAPI
WSPAccept(
    _In_ SOCKET Handle,
    _Out_writes_bytes_to_opt_(*addrlen, *addrlen) struct sockaddr FAR *SocketAddress,
    _Inout_opt_ LPINT SocketAddressLength,
    _In_opt_ LPCONDITIONPROC lpfnCondition,
    _In_opt_ DWORD_PTR dwCallbackData,
    _Out_ LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    SOCKET Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdAccept(Socket, Handle, SocketAddress, SocketAddressLength, lpfnCondition, dwCallbackData, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


static
BOOL
MsafdAcceptEx(
    _In_opt_ PSOCKET_INFORMATION ListenSocket,
    _In_opt_ PSOCKET_INFORMATION AcceptSocket,
    _Out_ PVOID lpOutputBuffer,
    _In_ DWORD dwReceiveDataLength,
    _In_ DWORD dwLocalAddressLength,
    _In_ DWORD dwRemoteAddressLength,
    _Out_ LPDWORD lpdwBytesReceived,
    _Inout_ LPOVERLAPPED lpOverlapped)
{
    AFD_SUPER_ACCEPT_INFO AcceptInfo;
    NTSTATUS              Status;
    PIO_STATUS_BLOCK      IoStatusBlock = (PIO_STATUS_BLOCK)lpOverlapped;

    /* Validate sockets */
    if (!ListenSocket || !AcceptSocket)
    {
       SetLastError(WSAENOTSOCK);
       return FALSE;
    }

    if (!lpOverlapped)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    /* Check if this socket is listening and that AcceptEx hasn't already been invoked */
    if (!ListenSocket->SharedData->Listening)
    {
       SetLastError(WSAEINVAL);
       return FALSE;
    }

    /* Make sure that the accept socket is not already opened or connected */
    if (AcceptSocket->SharedData->State != SocketOpen)
    {
        SetLastError(WSAEINVAL);
        return FALSE;
    }

    if (!lpOutputBuffer || !dwRemoteAddressLength)
    {
        SetLastError(WSAEFAULT);
        return FALSE;
    }

    /* Populate IOCTL super accept structure */
    AcceptInfo.SanActive = FALSE;
    AcceptInfo.FixAddressAlignment = TRUE;
    AcceptInfo.AcceptHandle = (HANDLE)AcceptSocket->Handle;
    AcceptInfo.ReceiveDataLength = dwReceiveDataLength;
    AcceptInfo.LocalAddressLength = dwLocalAddressLength;
    AcceptInfo.RemoteAddressLength = dwRemoteAddressLength;

    IoStatusBlock->Information = 0;
    IoStatusBlock->Status = STATUS_PENDING;
    
    Status = NtDeviceIoControlFile((HANDLE)ListenSocket->Handle,
                                   lpOverlapped->hEvent,
                                   NULL,
                                   lpOverlapped->hEvent ? NULL : lpOverlapped,
                                   IoStatusBlock,
                                   IOCTL_AFD_SUPER_ACCEPT,
                                   &AcceptInfo,
                                   sizeof(AcceptInfo),
                                   lpOutputBuffer,
                                   dwReceiveDataLength + dwLocalAddressLength + dwRemoteAddressLength);

    if (Status == STATUS_PENDING)
    {
        SetLastError(ERROR_IO_PENDING);
        return FALSE;
    }

    if (NT_SUCCESS(Status) && lpdwBytesReceived)
        *lpdwBytesReceived = IoStatusBlock->Information;

    SetLastError(TranslateNtStatusError(Status));

    return NT_SUCCESS(Status);
}

BOOL
WSPAPI
WSPAcceptEx(
    _In_ SOCKET sListenSocket,
    _In_ SOCKET sAcceptSocket,
    _Out_ PVOID lpOutputBuffer,
    _In_ DWORD dwReceiveDataLength,
    _In_ DWORD dwLocalAddressLength,
    _In_ DWORD dwRemoteAddressLength,
    _Out_ LPDWORD lpdwBytesReceived,
    _Inout_ LPOVERLAPPED lpOverlapped)
{
    PSOCKET_INFORMATION ListenSocket, AcceptSocket;
    BOOL Ret;

    ListenSocket = GetSocketStructure(sListenSocket);
    AcceptSocket = GetSocketStructure(sAcceptSocket);
    Ret = MsafdAcceptEx(ListenSocket, AcceptSocket, lpOutputBuffer, dwReceiveDataLength,
                        dwLocalAddressLength, dwRemoteAddressLength, lpdwBytesReceived,
                        lpOverlapped);
    if (ListenSocket)
        DereferenceSocket(ListenSocket);
    if (AcceptSocket)
        DereferenceSocket(AcceptSocket);
    return Ret;
}

VOID
WSPAPI
WSPGetAcceptExSockaddrs(
    IN PVOID lpOutputBuffer,
    IN DWORD dwReceiveDataLength,
    IN DWORD dwLocalAddressLength,
    IN DWORD dwRemoteAddressLength,
    OUT struct sockaddr **LocalSockaddr,
    OUT LPINT LocalSockaddrLength,
    OUT struct sockaddr **RemoteSockaddr,
    OUT LPINT RemoteSockaddrLength)
{
    /* AFD_SUPER_ACCEPT outputs the receive data, then the local and the
     * remote address areas.  An area holds its sockaddr at its start and the
     * sockaddr's length as a USHORT in its last two bytes; AFD leaves an
     * area of length 0 alone. */
    BYTE* LocalAddress = (BYTE *)lpOutputBuffer + dwReceiveDataLength;
    BYTE* RemoteAddress = LocalAddress + dwLocalAddressLength;
    USHORT Length;

    if (dwLocalAddressLength >= sizeof(Length))
    {
        RtlCopyMemory(&Length, LocalAddress + dwLocalAddressLength - sizeof(Length), sizeof(Length));
        *LocalSockaddr = (struct sockaddr *)LocalAddress;
        *LocalSockaddrLength = Length;
    }

    if (dwRemoteAddressLength >= sizeof(Length))
    {
        RtlCopyMemory(&Length, RemoteAddress + dwRemoteAddressLength - sizeof(Length), sizeof(Length));
        *RemoteSockaddr = (struct sockaddr *)RemoteAddress;
        *RemoteSockaddrLength = Length;
    }
}

static
VOID
NTAPI
MsafdConnectAPC(
    _In_ PVOID ApcContext,
    _In_ PIO_STATUS_BLOCK IoStatusBlock,
    _In_ ULONG Reserved)
{
    PMSAFD_CONNECT_APC_CONTEXT Context = ApcContext;

    TRACE("MsafdConnectAPC(%p %lx %lx)\n", ApcContext, IoStatusBlock->Status, IoStatusBlock->Information);

    PSOCKET_INFORMATION Socket = GetSocketStructure(Context->lpSocket);
    if (!Socket)
    {
        /* Closed before the connect completed */
        HeapFree(GlobalHeap, 0, ApcContext);
        return;
    }

    MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(IoStatusBlock->Status));
    if (IoStatusBlock->Status == STATUS_SUCCESS)
    {
        MsafdSetSharedData(Socket, State, SocketConnected);
        /* The connection's handle for the helper.  Without it the helper
         * keeps the socket's connection options until it has one. */
        MsafdGetTdiHandles(Socket, AFD_CONNECTION_HANDLE);
        MsafdSetSharedData(Socket, ConnectTime, GetCurrentTimeInSeconds());
    }

    /* Re-enable Async Event */
    SockReenableAsyncSelectEvent(Socket, FD_WRITE);

    /* FIXME: THIS IS NOT RIGHT!!! HACK HACK HACK! */
    SockReenableAsyncSelectEvent(Socket, FD_CONNECT);

    if (IoStatusBlock->Status == STATUS_SUCCESS && (Socket->HelperEvents & WSH_NOTIFY_CONNECT))
    {
        Socket->HelperData->WSHNotify(Socket->HelperContext,
                                      Socket->Handle,
                                      Socket->TdiAddressHandle,
                                      Socket->TdiConnectionHandle,
                                      WSH_NOTIFY_CONNECT);
    }
    else if (IoStatusBlock->Status != STATUS_SUCCESS && (Socket->HelperEvents & WSH_NOTIFY_CONNECT_ERROR))
    {
        Socket->HelperData->WSHNotify(Socket->HelperContext,
                                      Socket->Handle,
                                      Socket->TdiAddressHandle,
                                      Socket->TdiConnectionHandle,
                                      WSH_NOTIFY_CONNECT_ERROR);
    }

    DereferenceSocket(Socket);
    HeapFree(GlobalHeap, 0, ApcContext);
}

static
int
MsafdConnect(
    _In_opt_ PSOCKET_INFORMATION Socket,
    SOCKET Handle,
           const struct sockaddr * SocketAddress,
           int SocketAddressLength,
           LPWSABUF lpCallerData,
           LPWSABUF lpCalleeData,
           LPQOS lpSQOS,
           LPQOS lpGQOS,
           LPINT lpErrno)
{
    IO_STATUS_BLOCK            DummyIOSB;
    PIO_STATUS_BLOCK           IOSB = &DummyIOSB;
    PAFD_CONNECT_INFO          ConnectInfo = NULL;
    NTSTATUS                   Status;
    INT                        Errno;
    ULONG                      ConnectDataLength;
    ULONG                      InConnectDataLength;
    HANDLE                     SockEvent;
    int                        SocketDataLength;
    PMSAFD_CONNECT_APC_CONTEXT APCContext = NULL;
    PIO_APC_ROUTINE            APCFunction = NULL;
    UCHAR                      Buffer[128];

    TRACE("WSPConnect(%x)\n", Handle);

    if (!Socket)
    {
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    if (Socket->SharedData->AddressFamily == AF_UNIX &&
        (!SocketAddress || SocketAddressLength <= (INT)sizeof(ADDRESS_FAMILY) ||
         SocketAddressLength > Socket->SharedData->SizeOfRemoteAddress ||
         SocketAddress->sa_family != AF_UNIX))
    {
        if (lpErrno) *lpErrno = WSAEINVAL;
        return SOCKET_ERROR;
    }

    /* Bind us First */
    if (Socket->SharedData->State == SocketOpen)
    {
        INT BindAddressLength;
        PSOCKADDR BindAddress;
        INT BindError;

        /* Get the Wildcard Address */
        BindAddressLength = Socket->HelperData->MaxWSAddressLength;
        BindAddress = HeapAlloc(GetProcessHeap(), 0, BindAddressLength);
        if (!BindAddress)
        {
            return MsafdReturnWithErrno(STATUS_INSUFFICIENT_RESOURCES, lpErrno, 0, NULL);
        }
        Socket->HelperData->WSHGetWildcardSockaddr(Socket->HelperContext,
                                                   BindAddress,
                                                   &BindAddressLength);
        /* Bind it */
        BindError = WSPBind(Handle, BindAddress, BindAddressLength, lpErrno);
        HeapFree(GetProcessHeap(), 0, BindAddress);
        if (BindError == SOCKET_ERROR)
            return SOCKET_ERROR;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
        return SOCKET_ERROR;

    /* Set the Connect Data */
    if (lpCallerData != NULL)
    {
        ConnectDataLength = lpCallerData->len;
        Status = NtDeviceIoControlFile((HANDLE)Handle,
                                        SockEvent,
                                        NULL,
                                        NULL,
                                        IOSB,
                                        IOCTL_AFD_SET_CONNECT_DATA,
                                        lpCallerData->buf,
                                        ConnectDataLength,
                                        NULL,
                                        0);
        /* Wait for return */
        if (Status == STATUS_PENDING)
        {
            MsafdWaitForAlert(SockEvent);
            Status = IOSB->Status;
        }

        if (Status != STATUS_SUCCESS)
            goto Leave;
    }

    /* Calculate the size of SocketAddress->sa_data */
    SocketDataLength = SocketAddressLength - FIELD_OFFSET(struct sockaddr, sa_data);

    ConnectInfo = (PAFD_CONNECT_INFO)Buffer;

    int connectionInfoSize = FIELD_OFFSET(AFD_CONNECT_INFO, RemoteAddress.Address[0].Address[SocketDataLength]);

    if (connectionInfoSize > 128)
    {
        *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    /* Set up Address in TDI Format */
    ConnectInfo->RemoteAddress.TAAddressCount = 1;
    ConnectInfo->RemoteAddress.Address[0].AddressLength = SocketDataLength;
    ConnectInfo->RemoteAddress.Address[0].AddressType = SocketAddress->sa_family;
    RtlCopyMemory(ConnectInfo->RemoteAddress.Address[0].Address,
                  SocketAddress->sa_data,
                  SocketDataLength);

    /*
    * Disable FD_WRITE and FD_CONNECT
    * The latter fixes a race condition where the FD_CONNECT is re-enabled
    * at the end of this function right after the Async Thread disables it.
    * This should only happen at the *next* WSPConnect
    */
    if (Socket->SharedData->AsyncEvents & FD_CONNECT)
    {
        EnterCriticalSection(&Socket->Lock);
        Socket->SharedData->AsyncDisabledEvents |= FD_CONNECT | FD_WRITE;
        LeaveCriticalSection(&Socket->Lock);
    }

    /* Tell AFD that we want Connection Data back, have it allocate a buffer */
    if (lpCalleeData != NULL)
    {
        InConnectDataLength = lpCalleeData->len;
        Status = NtDeviceIoControlFile((HANDLE)Handle,
                                        SockEvent,
                                        NULL,
                                        NULL,
                                        IOSB,
                                        IOCTL_AFD_SET_CONNECT_DATA_SIZE,
                                        &InConnectDataLength,
                                        sizeof(InConnectDataLength),
                                        NULL,
                                        0);

        /* Wait for return */
        if (Status == STATUS_PENDING)
        {
            MsafdWaitForAlert(SockEvent);
            Status = IOSB->Status;
        }

        if (Status != STATUS_SUCCESS)
            goto Leave;
    }

    /* AFD doesn't seem to care if these are invalid, but let's 0 them anyways */
    ConnectInfo->Root = 0;
    ConnectInfo->UseSAN = FALSE;
    ConnectInfo->Unknown = 0;

    /* Verify if we should use APC */
    if (Socket->SharedData->NonBlocking)
    {
        APCContext = HeapAlloc(GlobalHeap, 0, sizeof(*APCContext));
        if (!APCContext)
        {
            ERR("Not enough memory for APC Context\n");
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Leave;
        }
        APCContext->lpSocket = Handle;
        APCFunction = &MsafdConnectAPC;
        MsafdStayLoaded();

        IOSB = &APCContext->IoStatusBlock;
    }

    IOSB->Status = STATUS_PENDING;
    IOSB->Information = 0;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Handle,
                                   APCFunction ? NULL : SockEvent,
                                   APCFunction,
                                   APCContext,
                                   IOSB,
                                   IOCTL_AFD_CONNECT,
                                   ConnectInfo,
                                   connectionInfoSize,
                                   NULL,
                                   0);
    if (Socket->SharedData->NonBlocking)
    {
        if (Status == STATUS_PENDING)
        {
            Status = STATUS_CANT_WAIT; // WSAEWOULDBLOCK
            goto Leave;
        }
        else
        {
            /* The request failed at once, so the APC does not run */
            if (NT_ERROR(Status))
                HeapFree(GlobalHeap, 0, APCContext);

            /* HACK: Allow APC to be processed */
            SleepEx(0, TRUE);
        }
    }
    else
    {
        /* Wait for completion if blocking */
        if (Status == STATUS_PENDING)
        {
            MsafdWaitForAlert(SockEvent);
            Status = IOSB->Status;
        }

        MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(Status));
        if (Status != STATUS_SUCCESS)
            goto Leave;

        MsafdSetSharedData(Socket, State, SocketConnected);
        /* The connection's handle for the helper.  Without it the helper
         * keeps the socket's connection options until it has one. */
        MsafdGetTdiHandles(Socket, AFD_CONNECTION_HANDLE);
        MsafdSetSharedData(Socket, ConnectTime, GetCurrentTimeInSeconds());
    }

    /* Get any pending connect data */
    if (lpCalleeData != NULL && Status == STATUS_SUCCESS)
    {
        IOSB = &DummyIOSB;
        Status = NtDeviceIoControlFile((HANDLE)Handle,
                                       SockEvent,
                                       NULL,
                                       NULL,
                                       IOSB,
                                       IOCTL_AFD_GET_CONNECT_DATA,
                                       NULL,
                                       0,
                                       lpCalleeData->buf,
                                       lpCalleeData->len);
        /* Wait for return */
        if (Status == STATUS_PENDING)
        {
            MsafdWaitForAlert(SockEvent);
            Status = IOSB->Status;
        }
    }

Leave:
    TRACE("Ending %lx\n", Status);

    NtClose(SockEvent);

    /* Re-enable Async Event */
    SockReenableAsyncSelectEvent(Socket, FD_WRITE);

    /* FIXME: THIS IS NOT RIGHT!!! HACK HACK HACK! */
    SockReenableAsyncSelectEvent(Socket, FD_CONNECT);

    if (Status == STATUS_SUCCESS && (Socket->HelperEvents & WSH_NOTIFY_CONNECT))
    {
        Errno = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                              Socket->Handle,
                                              Socket->TdiAddressHandle,
                                              Socket->TdiConnectionHandle,
                                              WSH_NOTIFY_CONNECT);

        if (Errno)
        {
            if (lpErrno) *lpErrno = Errno;
            return SOCKET_ERROR;
        }
    }
    else if (Status != STATUS_SUCCESS && (Socket->HelperEvents & WSH_NOTIFY_CONNECT_ERROR))
    {
        Errno = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                              Socket->Handle,
                                              Socket->TdiAddressHandle,
                                              Socket->TdiConnectionHandle,
                                              WSH_NOTIFY_CONNECT_ERROR);

        if (Errno)
        {
            if (lpErrno) *lpErrno = Errno;
            return SOCKET_ERROR;
        }
    }

    return MsafdReturnWithErrno(Status, lpErrno, 0, NULL);
}

int
WSPAPI
WSPConnect(SOCKET Handle,
           const struct sockaddr * SocketAddress,
           int SocketAddressLength,
           LPWSABUF lpCallerData,
           LPWSABUF lpCalleeData,
           LPQOS lpSQOS,
           LPQOS lpGQOS,
           LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    int Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdConnect(Socket, Handle, SocketAddress, SocketAddressLength, lpCallerData, lpCalleeData, lpSQOS, lpGQOS, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


static
BOOL
MsafdConnectEx(
    _In_opt_ PSOCKET_INFORMATION Socket,
    _In_ SOCKET Handle,
    _In_ const struct sockaddr *SocketAddress,
    _In_ int SocketAddressLength,
    _In_ PVOID lpSendBuffer,
    _In_ DWORD dwSendDataLength,
    _Out_ LPDWORD lpdwBytesSent,
    _Inout_ LPOVERLAPPED lpOverlapped)
{
    IO_STATUS_BLOCK DummyIOSB;
    PIO_STATUS_BLOCK IOSB = &DummyIOSB;
    PAFD_SUPER_CONNECT_INFO ConnectInfo = NULL;
    NTSTATUS Status;
    int SocketDataLength;
    UCHAR Buffer[128];

    if (!lpOverlapped)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!lpSendBuffer && dwSendDataLength)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!Socket)
    {
        SetLastError(WSAENOTSOCK);
        return FALSE;
    }

    
    /* Cannot call on connectionless socket */
    if (SocketAddressLength > ARRAYSIZE(Buffer) - sizeof(AFD_CONNECT_INFO) || Socket->SharedData->ServiceFlags1 & XP1_CONNECTIONLESS)
    {
        SetLastError(WSAEFAULT);
        return SOCKET_ERROR;
    }

    if (Socket->SharedData->State == SocketOpen)
    {
        /* Socket already must be bound */
        SetLastError(WSAEINVAL);
        return FALSE;
    }

    ConnectInfo = (PAFD_SUPER_CONNECT_INFO)Buffer;
    ConnectInfo->SanActive = FALSE;

    /* Calculate the size of SocketAddress->sa_data */
    SocketDataLength = SocketAddressLength - FIELD_OFFSET(struct sockaddr, sa_data);

    /* Set up Address in TDI Format */
    ConnectInfo->RemoteAddress.TAAddressCount = 1;
    ConnectInfo->RemoteAddress.Address[0].AddressLength = SocketDataLength;
    ConnectInfo->RemoteAddress.Address[0].AddressType = SocketAddress->sa_family;
    RtlCopyMemory(ConnectInfo->RemoteAddress.Address[0].Address,
                  SocketAddress->sa_data,
                  SocketDataLength);

    /*
     * Disable FD_WRITE and FD_CONNECT.
     * The latter fixes a race condition where the FD_CONNECT is re-enabled
     * at the end of this function right after the Async Thread disables it.
     * This should only happen at the *next* WSPConnect.
     */
    if (Socket->SharedData->AsyncEvents & FD_CONNECT)
    {
        EnterCriticalSection(&Socket->Lock);
        Socket->SharedData->AsyncDisabledEvents |= FD_CONNECT | FD_WRITE;
        LeaveCriticalSection(&Socket->Lock);
    }

    IOSB = (PIO_STATUS_BLOCK)lpOverlapped;
    IOSB->Status = STATUS_PENDING;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Handle,
                                   lpOverlapped->hEvent,
                                   NULL,
                                   lpOverlapped->hEvent ? NULL : lpOverlapped,
                                   IOSB,
                                   IOCTL_AFD_SUPER_CONNECT,
                                   ConnectInfo,
                                   FIELD_OFFSET(AFD_SUPER_CONNECT_INFO, RemoteAddress.Address[0].Address[SocketDataLength]),
                                   lpSendBuffer,
                                   dwSendDataLength);

    SetLastError(TranslateNtStatusError(Status));

    return Status == STATUS_SUCCESS;
}

BOOL
WSPAPI
WSPConnectEx(
    _In_ SOCKET Handle,
    _In_ const struct sockaddr *SocketAddress,
    _In_ int SocketAddressLength,
    _In_ PVOID lpSendBuffer,
    _In_ DWORD dwSendDataLength,
    _Out_ LPDWORD lpdwBytesSent,
    _Inout_ LPOVERLAPPED lpOverlapped)
{
    PSOCKET_INFORMATION Socket;
    BOOL Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdConnectEx(Socket, Handle, SocketAddress, SocketAddressLength, lpSendBuffer, dwSendDataLength, lpdwBytesSent, lpOverlapped);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


static
int
MsafdShutdown(
    _In_opt_ PSOCKET_INFORMATION Socket,
    SOCKET Handle,
            int HowTo,
            LPINT lpErrno)
{
    IO_STATUS_BLOCK         IOSB;
    AFD_DISCONNECT_INFO     DisconnectInfo;
    NTSTATUS                Status;
    HANDLE                  SockEvent;

    TRACE("Called\n");

    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
        return SOCKET_ERROR;

    /* Set AFD Disconnect Type */
    switch (HowTo)
    {
        case SD_RECEIVE:
            DisconnectInfo.DisconnectType = AFD_DISCONNECT_RECV;
            MsafdSetSharedData(Socket, ReceiveShutdown, TRUE);
            break;
        case SD_SEND:
            DisconnectInfo.DisconnectType= AFD_DISCONNECT_SEND;
            MsafdSetSharedData(Socket, SendShutdown, TRUE);
            break;
        case SD_BOTH:
            DisconnectInfo.DisconnectType = AFD_DISCONNECT_RECV | AFD_DISCONNECT_SEND;
            MsafdSetSharedData(Socket, ReceiveShutdown, TRUE);
            MsafdSetSharedData(Socket, SendShutdown, TRUE);
            break;
    }

    DisconnectInfo.Timeout.QuadPart = -1000000LL;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_DISCONNECT,
                                   &DisconnectInfo,
                                   sizeof(DisconnectInfo),
                                   NULL,
                                   0);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    TRACE("Ending\n");

    NtClose( SockEvent );

    MsafdSetSharedData(Socket, SocketLastError, TranslateNtStatusError(Status));
    return MsafdReturnWithErrno( Status, lpErrno, 0, NULL );
}

int
WSPAPI
WSPShutdown(SOCKET Handle,
            int HowTo,
            LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    int Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdShutdown(Socket, Handle, HowTo, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}



static
INT
MsafdGetSockName(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN SOCKET Handle,
               OUT LPSOCKADDR Name,
               IN OUT LPINT NameLength,
               OUT LPINT lpErrno)
{
    IO_STATUS_BLOCK         IOSB;
    ULONG                   TdiAddressSize;
    PTDI_ADDRESS_INFO       TdiAddress;
    PTRANSPORT_ADDRESS      SocketAddress;
    NTSTATUS                Status;
    HANDLE                  SockEvent;

    if (!Socket)
    {
       if (lpErrno) *lpErrno = WSAENOTSOCK;
       return SOCKET_ERROR;
    }

    if (!Name || !NameLength)
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
        return SOCKET_ERROR;

    /* Allocate a buffer for the address */
    TdiAddressSize =
        FIELD_OFFSET(TDI_ADDRESS_INFO, Address.Address[0].AddressType) +
        Socket->SharedData->SizeOfLocalAddress;
    TdiAddress = HeapAlloc(GlobalHeap, 0, TdiAddressSize);

    if ( TdiAddress == NULL )
    {
        NtClose( SockEvent );
        if (lpErrno) *lpErrno = WSAENOBUFS;
        return SOCKET_ERROR;
    }

    SocketAddress = &TdiAddress->Address;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_GET_SOCK_NAME,
                                   NULL,
                                   0,
                                   TdiAddress,
                                   TdiAddressSize);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    NtClose( SockEvent );

    if (NT_SUCCESS(Status))
    {
        if (*NameLength >= Socket->SharedData->SizeOfLocalAddress)
        {
            Name->sa_family = SocketAddress->Address[0].AddressType;
            RtlCopyMemory (Name->sa_data,
                           SocketAddress->Address[0].Address,
                           SocketAddress->Address[0].AddressLength);
            *NameLength = Socket->SharedData->SizeOfLocalAddress;
            if (Name->sa_family == AF_UNIX && Name->sa_data[0])
            {
                const CHAR *end = memchr(Name->sa_data, 0, SocketAddress->Address[0].AddressLength);
                if (end)
                    *NameLength = (INT)(end - (const CHAR *)Name + 1);
            }
            TRACE("NameLength %d Address: %x Port %x\n",
                          *NameLength, ((struct sockaddr_in *)Name)->sin_addr.s_addr,
                          ((struct sockaddr_in *)Name)->sin_port);
            HeapFree(GlobalHeap, 0, TdiAddress);
            return 0;
        }
        else
        {
            HeapFree(GlobalHeap, 0, TdiAddress);
            if (lpErrno) *lpErrno = WSAEFAULT;
            return SOCKET_ERROR;
        }
    }

    HeapFree(GlobalHeap, 0, TdiAddress);

    return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );
}

INT
WSPAPI
WSPGetSockName(IN SOCKET Handle,
               OUT LPSOCKADDR Name,
               IN OUT LPINT NameLength,
               OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdGetSockName(Socket, Handle, Name, NameLength, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}



static
INT
MsafdGetPeerName(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN SOCKET s,
               OUT LPSOCKADDR Name,
               IN OUT LPINT NameLength,
               OUT LPINT lpErrno)
{
    IO_STATUS_BLOCK         IOSB;
    ULONG                   TdiAddressSize;
    PTRANSPORT_ADDRESS      SocketAddress;
    NTSTATUS                Status;
    HANDLE                  SockEvent;

    if (!Socket)
    {
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    if (Socket->SharedData->State != SocketConnected)
    {
        if (lpErrno) *lpErrno = WSAENOTCONN;
        return SOCKET_ERROR;
    }

    if (!Name || !NameLength)
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
        return SOCKET_ERROR;

    /* Allocate a buffer for the address */
    TdiAddressSize = sizeof(TRANSPORT_ADDRESS) + Socket->SharedData->SizeOfRemoteAddress;
    SocketAddress = HeapAlloc(GlobalHeap, 0, TdiAddressSize);

    if ( SocketAddress == NULL )
    {
        NtClose( SockEvent );
        if (lpErrno) *lpErrno = WSAENOBUFS;
        return SOCKET_ERROR;
    }

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_GET_PEER_NAME,
                                   NULL,
                                   0,
                                   SocketAddress,
                                   TdiAddressSize);

    /* Wait for return */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    NtClose( SockEvent );

    if (NT_SUCCESS(Status))
    {
        if (*NameLength >= Socket->SharedData->SizeOfRemoteAddress)
        {
            Name->sa_family = SocketAddress->Address[0].AddressType;
            RtlCopyMemory (Name->sa_data,
                           SocketAddress->Address[0].Address,
                           SocketAddress->Address[0].AddressLength);
            *NameLength = Socket->SharedData->SizeOfRemoteAddress;
            TRACE("NameLength %d Address: %x Port %x\n",
                          *NameLength, ((struct sockaddr_in *)Name)->sin_addr.s_addr,
                          ((struct sockaddr_in *)Name)->sin_port);
            HeapFree(GlobalHeap, 0, SocketAddress);
            return 0;
        }
        else
        {
            HeapFree(GlobalHeap, 0, SocketAddress);
            if (lpErrno) *lpErrno = WSAEFAULT;
            return SOCKET_ERROR;
        }
    }

    HeapFree(GlobalHeap, 0, SocketAddress);

    return MsafdReturnWithErrno ( Status, lpErrno, 0, NULL );
}

INT
WSPAPI
WSPGetPeerName(IN SOCKET s,
               OUT LPSOCKADDR Name,
               IN OUT LPINT NameLength,
               OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(s);
    Ret = MsafdGetPeerName(Socket, s, Name, NameLength, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


/* SIO_ADDRESS_LIST_QUERY: the addresses a socket can be bound to */
static
INT
MsafdGetAddressList(
    _In_ PSOCKET_INFORMATION Socket,
    _Out_writes_bytes_opt_(cbOutBuffer) LPVOID lpvOutBuffer,
    _In_ DWORD cbOutBuffer,
    _Out_ LPDWORD lpcbRet)
{
    LPINTERFACE_INFO Interfaces = NULL;
    PSOCKET_ADDRESS_LIST List = lpvOutBuffer;
    struct sockaddr_in *Address;
    DWORD Size, Bytes = 0, Count = 0, Needed, i;
    INT Errno, Valid = 0;

    *lpcbRet = 0;
    if (!IS_INTRESOURCE(lpvOutBuffer) && cbOutBuffer != 0 && cbOutBuffer < sizeof(INT))
        return WSAEINVAL;

    /* The helper does not tell how large the buffer has to be */
    if (Socket->SharedData->AddressFamily == AF_INET)
    {
        for (Size = 16 * sizeof(*Interfaces); ; Size *= 2)
        {
            Interfaces = HeapAlloc(GlobalHeap, 0, Size);
            if (!Interfaces)
                return WSAENOBUFS;

            Errno = Socket->HelperData->WSHIoctl(Socket->HelperContext,
                                                 Socket->Handle,
                                                 Socket->TdiAddressHandle,
                                                 Socket->TdiConnectionHandle,
                                                 SIO_GET_INTERFACE_LIST,
                                                 NULL,
                                                 0,
                                                 Interfaces,
                                                 Size,
                                                 &Bytes,
                                                 NULL,
                                                 NULL,
                                                 NULL);
            if (Errno == NO_ERROR)
                break;

            HeapFree(GlobalHeap, 0, Interfaces);
            if (Errno != WSAEFAULT || Size >= 4096 * sizeof(*Interfaces))
                return Errno;
        }
        Count = Bytes / sizeof(*Interfaces);
    }

    for (i = 0; i < Count; i++)
    {
        /* Neither loopback nor an interface that has no address (yet) */
        if ((Interfaces[i].iiFlags & IFF_LOOPBACK) ||
            Interfaces[i].iiAddress.AddressIn.sin_addr.s_addr == INADDR_ANY)
        {
            continue;
        }
        Interfaces[Valid++] = Interfaces[i];
    }

    Needed = FIELD_OFFSET(SOCKET_ADDRESS_LIST, Address) +
             Valid * (sizeof(SOCKET_ADDRESS) + sizeof(struct sockaddr_in));
    *lpcbRet = Needed;
    if (IS_INTRESOURCE(lpvOutBuffer) || cbOutBuffer < Needed)
    {
        Errno = WSAEFAULT;
    }
    else
    {
        List->iAddressCount = Valid;
        Address = (struct sockaddr_in *)&List->Address[Valid];
        for (i = 0; i < (DWORD)Valid; i++)
        {
            ZeroMemory(&Address[i], sizeof(Address[i]));
            Address[i].sin_family = AF_INET;
            Address[i].sin_addr = Interfaces[i].iiAddress.AddressIn.sin_addr;
            List->Address[i].lpSockaddr = (LPSOCKADDR)&Address[i];
            List->Address[i].iSockaddrLength = sizeof(Address[i]);
        }
        Errno = NO_ERROR;
    }

    if (Interfaces)
        HeapFree(GlobalHeap, 0, Interfaces);
    return Errno;
}

static
INT
MsafdIoctl(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN  SOCKET Handle,
         IN  DWORD dwIoControlCode,
         IN  LPVOID lpvInBuffer,
         IN  DWORD cbInBuffer,
         OUT LPVOID lpvOutBuffer,
         IN  DWORD cbOutBuffer,
         OUT LPDWORD lpcbBytesReturned,
         IN  LPWSAOVERLAPPED lpOverlapped,
         IN  LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine,
         IN  LPWSATHREADID lpThreadId,
         OUT LPINT lpErrno)
{
    BOOL NeedsCompletion = lpOverlapped != NULL;
    BOOLEAN NonBlocking;
    INT Errno = NO_ERROR, Ret = SOCKET_ERROR;
    DWORD cbRet = 0;

    if (!Socket)
    {
        if(lpErrno)
            *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    if (!lpcbBytesReturned && !lpOverlapped)
    {
        if(lpErrno)
            *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    switch( dwIoControlCode )
    {
        case FIONBIO:
            if( cbInBuffer < sizeof(INT) || IS_INTRESOURCE(lpvInBuffer) )
            {
                Errno = WSAEFAULT;
                break;
            }
            NonBlocking = *((PULONG)lpvInBuffer) ? TRUE : FALSE;
            /* Don't allow to go in blocking mode if WSPAsyncSelect or WSPEventSelect is pending */
            if (!NonBlocking)
            {
                /* If there is an WSPAsyncSelect pending, fail with WSAEINVAL */
                if (Socket->SharedData->AsyncEvents & (~Socket->SharedData->AsyncDisabledEvents))
                {
                    Errno = WSAEINVAL;
                    break;
                }
                /* If there is an WSPEventSelect pending, fail with WSAEINVAL */
                if (Socket->NetworkEvents)
                {
                    Errno = WSAEINVAL;
                    break;
                }
            }
            MsafdSetSharedData(Socket, NonBlocking, NonBlocking ? 1 : 0);
            NeedsCompletion = FALSE;
            Errno = SetSocketInformation(Socket, AFD_INFO_BLOCKING_MODE, &NonBlocking, NULL, NULL, lpOverlapped, lpCompletionRoutine);
            if (Errno == NO_ERROR)
                Ret = NO_ERROR;
            break;
        case FIONREAD:
            if (IS_INTRESOURCE(lpvOutBuffer) || cbOutBuffer == 0)
            {
                cbRet = sizeof(ULONG);
                Errno = WSAEFAULT;
                break;
            }
            if (cbOutBuffer < sizeof(ULONG))
            {
                Errno = WSAEINVAL;
                break;
            }
            NeedsCompletion = FALSE;
            Errno = GetSocketInformation(Socket, AFD_INFO_RECEIVE_CONTENT_SIZE, NULL, (PULONG)lpvOutBuffer, NULL, lpOverlapped, lpCompletionRoutine);
            if (Errno == NO_ERROR)
            {
                cbRet = sizeof(ULONG);
                Ret = NO_ERROR;
            }
            break;
        case SIOCATMARK:
            if (IS_INTRESOURCE(lpvOutBuffer) || cbOutBuffer == 0)
            {
                cbRet = sizeof(BOOL);
                Errno = WSAEFAULT;
                break;
            }
            if (cbOutBuffer < sizeof(BOOL))
            {
                Errno = WSAEINVAL;
                break;
            }
            if (Socket->SharedData->SocketType != SOCK_STREAM)
            {
                Errno = WSAEINVAL;
                break;
            }

            /* FIXME: Return false if OOBINLINE is true for now
               We should MSG_PEEK|MSG_OOB check with driver
            */
            *(BOOL*)lpvOutBuffer = !Socket->SharedData->OobInline;

            cbRet = sizeof(BOOL);
            Errno = NO_ERROR;
            Ret = NO_ERROR;
            break;
        case SIO_BASE_HANDLE:
        case SIO_BSP_HANDLE:
        case SIO_BSP_HANDLE_SELECT:
        case SIO_BSP_HANDLE_POLL:
            if (IS_INTRESOURCE(lpvOutBuffer) || cbOutBuffer == 0)
            {
                cbRet = sizeof(SOCKET);
                Errno = WSAEFAULT;
                break;
            }
            if (cbOutBuffer < sizeof(SOCKET))
            {
                Errno = WSAEINVAL;
                break;
            }

            *(SOCKET *)lpvOutBuffer = Handle;
            cbRet = sizeof(SOCKET);
            Errno = NO_ERROR;
            Ret = NO_ERROR;
            break;
        case SIO_GET_EXTENSION_FUNCTION_POINTER:
            if (cbOutBuffer == 0)
            {
                cbRet = sizeof(PVOID);
                Errno = WSAEFAULT;
                break;
            }

            if (cbInBuffer < sizeof(GUID) ||
                cbOutBuffer < sizeof(PVOID))
            {
                Errno = WSAEINVAL;
                break;
            }

            {
                GUID AcceptExGUID = WSAID_ACCEPTEX;
                GUID ConnectExGUID = WSAID_CONNECTEX;
                GUID DisconnectExGUID = WSAID_DISCONNECTEX;
                GUID GetAcceptExSockaddrsGUID = WSAID_GETACCEPTEXSOCKADDRS;

                if (IsEqualGUID(&AcceptExGUID, lpvInBuffer))
                {
                    *((PVOID *)lpvOutBuffer) = WSPAcceptEx;
                    cbRet = sizeof(PVOID);
                    Errno = NO_ERROR;
                    Ret = NO_ERROR;
                }
                else if (IsEqualGUID(&ConnectExGUID, lpvInBuffer))
                {
                    *((PVOID *)lpvOutBuffer) = WSPConnectEx;
                    cbRet = sizeof(PVOID);
                    Errno = NO_ERROR;
                    Ret = NO_ERROR;
                }
                else if (IsEqualGUID(&DisconnectExGUID, lpvInBuffer))
                {
                    *((PVOID *)lpvOutBuffer) = WSPDisconnectEx;
                    cbRet = sizeof(PVOID);
                    Errno = NO_ERROR;
                    Ret = NO_ERROR;
                }
                else if (IsEqualGUID(&GetAcceptExSockaddrsGUID, lpvInBuffer))
                {
                    *((PVOID *)lpvOutBuffer) = WSPGetAcceptExSockaddrs;
                    cbRet = sizeof(PVOID);
                    Errno = NO_ERROR;
                    Ret = NO_ERROR;
                }
                else
                {
                    ERR("Querying unknown extension function: %x\n", ((GUID*)lpvInBuffer)->Data1);
                    Errno = WSAEOPNOTSUPP;
                }
            }

            break;
        case SIO_ADDRESS_LIST_QUERY:
            Errno = MsafdGetAddressList(Socket, lpvOutBuffer, cbOutBuffer, &cbRet);
            if (Errno == NO_ERROR)
                Ret = NO_ERROR;
            break;
        default:
            MsafdUpdateSharedTdiHandles(Socket);
            Errno = Socket->HelperData->WSHIoctl(Socket->HelperContext,
                                                 Handle,
                                                 Socket->TdiAddressHandle,
                                                 Socket->TdiConnectionHandle,
                                                 dwIoControlCode,
                                                 lpvInBuffer,
                                                 cbInBuffer,
                                                 lpvOutBuffer,
                                                 cbOutBuffer,
                                                 &cbRet,
                                                 lpOverlapped,
                                                 lpCompletionRoutine,
                                                 &NeedsCompletion);

            if (Errno == NO_ERROR)
                Ret = NO_ERROR;
            break;
    }
    if (lpOverlapped && NeedsCompletion)
    {
        lpOverlapped->Internal = Errno;
        lpOverlapped->InternalHigh = cbRet;
        if (lpCompletionRoutine != NULL)
        {
            lpCompletionRoutine(Errno, cbRet, lpOverlapped, 0);
        }
        if (lpOverlapped->hEvent)
            SetEvent(lpOverlapped->hEvent);
        if (!PostQueuedCompletionStatus((HANDLE)Handle, cbRet, 0, lpOverlapped))
        {
            ERR("PostQueuedCompletionStatus failed %d\n", GetLastError());
        }
        return NO_ERROR;
    }
    if (lpErrno)
        *lpErrno = Errno;
    if (lpcbBytesReturned)
        *lpcbBytesReturned = cbRet;
    return Ret;
}

INT
WSPAPI
WSPIoctl(IN  SOCKET Handle,
         IN  DWORD dwIoControlCode,
         IN  LPVOID lpvInBuffer,
         IN  DWORD cbInBuffer,
         OUT LPVOID lpvOutBuffer,
         IN  DWORD cbOutBuffer,
         OUT LPDWORD lpcbBytesReturned,
         IN  LPWSAOVERLAPPED lpOverlapped,
         IN  LPWSAOVERLAPPED_COMPLETION_ROUTINE lpCompletionRoutine,
         IN  LPWSATHREADID lpThreadId,
         OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdIoctl(Socket, Handle, dwIoControlCode, lpvInBuffer, cbInBuffer, lpvOutBuffer, cbOutBuffer, lpcbBytesReturned, lpOverlapped, lpCompletionRoutine, lpThreadId, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}



static
INT
MsafdGetSockOpt(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN SOCKET Handle,
              IN INT Level,
              IN INT OptionName,
              OUT CHAR FAR* OptionValue,
              IN OUT LPINT OptionLength,
              OUT LPINT lpErrno)
{
    SOCK_SHARED_INFO SharedData;
    WSAPROTOCOL_INFOW ProtocolInfo;
    IO_STATUS_BLOCK IoStatusBlock;
    NTSTATUS Status;
    HANDLE Event;
    PVOID Buffer;
    INT BufferSize;
    BOOL BoolBuffer;
    DWORD DwordBuffer;
    INT Errno;

    TRACE("Called\n");

    if (Socket == NULL)
    {
        if ((Level == SOL_SOCKET) && (OptionName == SO_PROTOCOL_INFOW) &&
            OptionLength && OptionValue)
        {
            if (*OptionLength < sizeof(ProtocolInfo))
            {
                *OptionLength = sizeof(ProtocolInfo);
                if (lpErrno) *lpErrno = WSAEFAULT;
                return SOCKET_ERROR;
            }

            Status = NtCreateEvent(&Event,
                                   EVENT_ALL_ACCESS,
                                   NULL,
                                   SynchronizationEvent,
                                   FALSE);
            if (!NT_SUCCESS(Status))
            {
                if (lpErrno) *lpErrno = TranslateNtStatusError(Status);
                return SOCKET_ERROR;
            }

            Status = NtDeviceIoControlFile((HANDLE)Handle,
                                           Event,
                                           NULL,
                                           NULL,
                                           &IoStatusBlock,
                                           IOCTL_AFD_GET_CONTEXT,
                                           NULL,
                                           0,
                                           &SharedData,
                                           sizeof(SharedData));
            if (Status == STATUS_PENDING)
            {
                MsafdWaitForAlert(Event);
                Status = IoStatusBlock.Status;
            }
            NtClose(Event);

            if (NT_SUCCESS(Status))
            {
                RtlZeroMemory(&ProtocolInfo, sizeof(ProtocolInfo));
                ProtocolInfo.dwServiceFlags1 = SharedData.ServiceFlags1;
                ProtocolInfo.dwProviderFlags = SharedData.ProviderFlags;
                ProtocolInfo.dwCatalogEntryId = 1;
                ProtocolInfo.iAddressFamily = SharedData.AddressFamily;
                ProtocolInfo.iSocketType = SharedData.SocketType;
                ProtocolInfo.iProtocol = SharedData.Protocol;
                RtlCopyMemory(OptionValue, &ProtocolInfo, sizeof(ProtocolInfo));
                *OptionLength = sizeof(ProtocolInfo);
                if (lpErrno) *lpErrno = NO_ERROR;
                return NO_ERROR;
            }
        }

        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }
    if (!OptionLength || !OptionValue)
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    switch (Level)
    {
        case SOL_SOCKET:
            switch (OptionName)
            {
                case SO_TYPE:
                    Buffer = &Socket->SharedData->SocketType;
                    BufferSize = sizeof(INT);
                    break;

                case SO_RCVBUF:
                    Buffer = &Socket->SharedData->SizeOfRecvBuffer;
                    BufferSize = sizeof(ULONG);
                    break;

                case SO_SNDBUF:
                    Buffer = &Socket->SharedData->SizeOfSendBuffer;
                    BufferSize = sizeof(ULONG);
                    break;

                case SO_ACCEPTCONN:
                    BoolBuffer = Socket->SharedData->Listening;
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_BROADCAST:
                    BoolBuffer = Socket->SharedData->Broadcast;
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_DEBUG:
                    BoolBuffer = Socket->SharedData->Debug;
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_DONTLINGER:
                    BoolBuffer = (Socket->SharedData->LingerData.l_onoff == 0);
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_LINGER:
                    if (Socket->SharedData->SocketType == SOCK_DGRAM)
                    {
                        if (lpErrno) *lpErrno = WSAENOPROTOOPT;
                        return SOCKET_ERROR;
                    }
                    Buffer = &Socket->SharedData->LingerData;
                    BufferSize = sizeof(struct linger);
                    break;

                case SO_OOBINLINE:
                    BoolBuffer = (Socket->SharedData->OobInline != 0);
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_KEEPALIVE:
                case SO_DONTROUTE:
                   /* These guys go directly to the helper */
                   goto SendToHelper;

                case SO_CONDITIONAL_ACCEPT:
                    BoolBuffer = (Socket->SharedData->UseDelayedAcceptance != 0);
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_REUSEADDR:
                    BoolBuffer = (Socket->SharedData->ReuseAddresses != 0);
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_EXCLUSIVEADDRUSE:
                    BoolBuffer = (Socket->SharedData->ExclusiveAddressUse != 0);
                    Buffer = &BoolBuffer;
                    BufferSize = sizeof(BOOL);
                    break;

                case SO_ERROR:
                    Buffer = &Socket->SharedData->SocketLastError;
                    BufferSize = sizeof(INT);
                    break;

                case SO_CONNECT_TIME:
                    if (Socket->SharedData->ConnectTime)
                        DwordBuffer = GetCurrentTimeInSeconds() - Socket->SharedData->ConnectTime;
                    else
                        DwordBuffer = -1;
                    Buffer = &DwordBuffer;
                    BufferSize = sizeof(DWORD);
                    break;

                case SO_SNDTIMEO:
                    Buffer = &Socket->SharedData->SendTimeout;
                    BufferSize = sizeof(DWORD);
                    break;
                case SO_RCVTIMEO:
                    Buffer = &Socket->SharedData->RecvTimeout;
                    BufferSize = sizeof(DWORD);
                    break;
                case SO_PROTOCOL_INFOW:
                    Buffer = &Socket->ProtocolInfo;
                    BufferSize = sizeof(Socket->ProtocolInfo);
                    break;

                case SO_GROUP_ID:
                case SO_GROUP_PRIORITY:
                case SO_MAX_MSG_SIZE:

                default:
                    DbgPrint("MSAFD: Get unknown optname %x\n", OptionName);
                    if (lpErrno) *lpErrno = WSAENOPROTOOPT;
                    return SOCKET_ERROR;
            }

            if (*OptionLength < BufferSize)
            {
                if (lpErrno) *lpErrno = WSAEFAULT;
                *OptionLength = BufferSize;
                return SOCKET_ERROR;
            }
            RtlCopyMemory(OptionValue, Buffer, BufferSize);

            return 0;

        case SOL_INTERNAL:
            /* Between msafd and the helper only */
            if (lpErrno) *lpErrno = WSAEINVAL;
            return SOCKET_ERROR;

        default:
            /* The other levels are the helper's, which says which it has */
            break;
    }

SendToHelper:
    MsafdUpdateSharedTdiHandles(Socket);

    /* The helper reads and writes the caller's buffers: a bad one is
     * WSAEFAULT */
    _SEH2_TRY
    {
        Errno = Socket->HelperData->WSHGetSocketInformation(Socket->HelperContext,
                                                            Handle,
                                                            Socket->TdiAddressHandle,
                                                            Socket->TdiConnectionHandle,
                                                            Level,
                                                            OptionName,
                                                            OptionValue,
                                                            (LPINT)OptionLength);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Errno = WSAEFAULT;
    }
    _SEH2_END;
    if (lpErrno) *lpErrno = Errno;
    return (Errno == NO_ERROR) ? NO_ERROR : SOCKET_ERROR;
}

INT
WSPAPI
WSPGetSockOpt(IN SOCKET Handle,
              IN INT Level,
              IN INT OptionName,
              OUT CHAR FAR* OptionValue,
              IN OUT LPINT OptionLength,
              OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(Handle);
    Ret = MsafdGetSockOpt(Socket, Handle, Level, OptionName, OptionValue, OptionLength, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


/*
 * Makes the socket Handle, which ConnectEx connected or AcceptEx accepted
 * for Listener, the connected socket it now is.  The helper hears of the
 * connect, or of the accept (and the socket gets Listener's options).
 */
static
INT
MsafdUpdateContext(
    _In_ SOCKET Handle,
    _In_opt_ PSOCKET_INFORMATION Listener,
    _Out_ LPINT lpErrno)
{
    IO_STATUS_BLOCK            DummyIOSB;
    PIO_STATUS_BLOCK           IOSB = &DummyIOSB;
    NTSTATUS                   Status;
    SOCK_SHARED_INFO SharedData;
    HANDLE SockEvent;
    INT Errno;
    DWORD NotifyEvent = Listener ? WSH_NOTIFY_ACCEPT : WSH_NOTIFY_CONNECT;
    PSOCKET_INFORMATION Socket = GetSocketStructure(Handle);

    if (!Socket)
    {
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    if (Socket->SharedData->State == SocketConnected &&
        Socket->TdiConnectionHandle)
    {
        DereferenceSocket(Socket);
        return NO_ERROR;
    }

    /* Get the socket context from AFD because when ConnectEx is used, this information is not updated. */
    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
        goto Quit;

    Status = NtDeviceIoControlFile((HANDLE)Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   IOSB,
                                   IOCTL_AFD_GET_CONTEXT,
                                   NULL,
                                   0,
                                   &SharedData,
                                   sizeof(SharedData));
    
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB->Status;
    }

    if (!NT_SUCCESS(Status))
    {
        NtClose(SockEvent);
        goto Quit;
    }

    MsafdSetSharedData(Socket, State, SharedData.State);

    if (SharedData.State != SocketConnected)
    {
        NtClose(SockEvent);
        DereferenceSocket(Socket);
        if (lpErrno) *lpErrno = WSAENOTCONN;
        return SOCKET_ERROR;
    }

    NtClose(SockEvent);

    /* Socket is now connected, update usermode msafd socket structure, same as the end of WSPConnect */
    Status = MsafdGetTdiHandles(Socket, AFD_CONNECTION_HANDLE | AFD_ADDRESS_HANDLE);

    /* Bail out if the socket was destroyed */
    if (!NT_SUCCESS(Status))
        goto Quit;

    MsafdSetSharedData(Socket, ConnectTime, SharedData.ConnectTime);

    /* Re-enable Async Event */
    SockReenableAsyncSelectEvent(Socket, FD_WRITE);

    /* FIXME: THIS IS NOT RIGHT!!! HACK HACK HACK! */
    SockReenableAsyncSelectEvent(Socket, FD_CONNECT);

    /* An accepted socket has the listening socket's options from now on */
    if (Listener)
    {
        Errno = MsafdInheritListenerOptions(Listener, Socket);
        if (Errno != NO_ERROR)
        {
            DereferenceSocket(Socket);
            if (lpErrno) *lpErrno = Errno;
            return SOCKET_ERROR;
        }
    }

    if (Socket->HelperEvents & NotifyEvent)
    {
        Errno = Socket->HelperData->WSHNotify(Socket->HelperContext,
                                              Socket->Handle,
                                              Socket->TdiAddressHandle,
                                              Socket->TdiConnectionHandle,
                                              NotifyEvent);
        if (Errno != NO_ERROR)
        {
            DereferenceSocket(Socket);
            if (lpErrno) *lpErrno = Errno;
            return SOCKET_ERROR;
        }
    }

Quit:
    DereferenceSocket(Socket);
    if (Status == STATUS_SUCCESS)
        return NO_ERROR;
    if (lpErrno) *lpErrno = TranslateNtStatusError(Status);
    return SOCKET_ERROR;
}

INT
NTAPI
MsafdUpdateConnectionContext(
    _In_ SOCKET Handle,
    _Out_ LPINT lpErrno)
{
    return MsafdUpdateContext(Handle, NULL, lpErrno);
}

/*
 * SO_UPDATE_ACCEPT_CONTEXT: the socket Handle, which AcceptEx accepted for
 * the listening socket ListenHandle names, is the connected socket it now
 * is, with the listening socket's options.
 */
static
INT
MsafdUpdateAcceptContext(
    _In_ SOCKET Handle,
    _In_reads_bytes_(Length) CONST CHAR FAR *ListenHandle,
    _In_ INT Length,
    _Out_ LPINT lpErrno)
{
    PSOCKET_INFORMATION Listener;
    SOCKET ListenSocket;
    INT Result;

    if (!ListenHandle || Length < (INT)sizeof(SOCKET))
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }
    RtlCopyMemory(&ListenSocket, ListenHandle, sizeof(ListenSocket));

    Listener = GetSocketStructure(ListenSocket);
    if (!Listener)
    {
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }

    Result = MsafdUpdateContext(Handle, Listener, lpErrno);
    DereferenceSocket(Listener);
    return Result;
}

static
INT
MsafdSetSockOpt(
    _In_opt_ PSOCKET_INFORMATION Socket,
    IN  SOCKET s,
    IN  INT level,
    IN  INT optname,
    IN  CONST CHAR FAR* optval,
    IN  INT optlen,
    OUT LPINT lpErrno)
{
    struct linger Linger;
    ULONG Value;
    BOOL Enable;
    INT Errno;

    if (Socket == NULL)
    {
        if (lpErrno) *lpErrno = WSAENOTSOCK;
        return SOCKET_ERROR;
    }
    if (!optval && optlen)
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }


    /* SOL_INTERNAL is between msafd and the helper only */
    if (level == SOL_INTERNAL)
    {
        if (lpErrno) *lpErrno = WSAEINVAL;
        return SOCKET_ERROR;
    }

    /* FIXME: We should handle some more cases here */
    if (level == SOL_SOCKET)
    {
        switch (optname)
        {
           case SO_BROADCAST:
              if (optlen < sizeof(BOOL))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              Enable = (*optval != 0) ? 1 : 0;
              MsafdSetSharedData(Socket, Broadcast, Enable);
              return NO_ERROR;

           case SO_OOBINLINE:
              if (optlen < sizeof(BOOL))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              Enable = (*optval != 0) ? 1 : 0;
              MsafdSetSharedData(Socket, OobInline, Enable);
              return NO_ERROR;

           case SO_DONTLINGER:
              if (optlen < sizeof(BOOL))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              Enable = (*optval != 0) ? 0 : 1;
              MsafdSetSharedData(Socket, LingerData.l_onoff, Enable);
              return NO_ERROR;

           case SO_REUSEADDR:
              if (optlen < sizeof(BOOL))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              Enable = (*optval != 0) ? 1 : 0;
              MsafdSetSharedData(Socket, ReuseAddresses, Enable);
              return NO_ERROR;

           case SO_EXCLUSIVEADDRUSE:
              if (optlen < sizeof(BOOL))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              Enable = (*optval != 0) ? 1 : 0;
              MsafdSetSharedData(Socket, ExclusiveAddressUse, Enable);
              return NO_ERROR;

           case SO_LINGER:
              if (optlen < sizeof(struct linger))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }
              RtlCopyMemory(&Linger, optval, sizeof(Linger));
              MsafdSetSharedData(Socket, LingerData, Linger);
              return NO_ERROR;

           case SO_SNDBUF:
              if (optlen < sizeof(ULONG))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }

              /* AFD keeps its window (it refuses the change on a stream
               * socket that is not connected yet); getsockopt() returns what
               * was set */
              SetSocketInformation(Socket,
                                   AFD_INFO_SEND_WINDOW_SIZE,
                                   NULL,
                                   (PULONG)optval,
                                   NULL,
                                   NULL,
                                   NULL);
              Value = *(PULONG)optval;
              MsafdSetSharedData(Socket, SizeOfSendBuffer, Value);

              return NO_ERROR;

           case SO_RCVBUF:
              if (optlen < sizeof(ULONG))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }

              /* As SO_SNDBUF */
              SetSocketInformation(Socket,
                                   AFD_INFO_RECEIVE_WINDOW_SIZE,
                                   NULL,
                                   (PULONG)optval,
                                   NULL,
                                   NULL,
                                   NULL);
              Value = *(PULONG)optval;
              MsafdSetSharedData(Socket, SizeOfRecvBuffer, Value);

              return NO_ERROR;

           case SO_UPDATE_CONNECT_CONTEXT:
              return MsafdUpdateConnectionContext(s, lpErrno);

           case SO_UPDATE_ACCEPT_CONTEXT:
              return MsafdUpdateAcceptContext(s, optval, optlen, lpErrno);

           case SO_ERROR:
              if (optlen < sizeof(INT))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }

              RtlCopyMemory(&Value, optval, sizeof(Value));
              MsafdSetSharedData(Socket, SocketLastError, Value);
              return NO_ERROR;

           case SO_SNDTIMEO:
              if (optlen < sizeof(DWORD))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }

              RtlCopyMemory(&Value, optval, sizeof(Value));
              MsafdSetSharedData(Socket, SendTimeout, Value);
              return NO_ERROR;

           case SO_RCVTIMEO:
              if (optlen < sizeof(DWORD))
              {
                  if (lpErrno) *lpErrno = WSAEFAULT;
                  return SOCKET_ERROR;
              }

              RtlCopyMemory(&Value, optval, sizeof(Value));
              MsafdSetSharedData(Socket, RecvTimeout, Value);
              return NO_ERROR;

           case SO_KEEPALIVE:
           case SO_DONTROUTE:
              /* These go directly to the helper dll */
              goto SendToHelper;

           default:
              /* Obviously this is a hack */
              ERR("MSAFD: Set unknown optname %x\n", optname);
              return NO_ERROR;
        }
    }

SendToHelper:
    MsafdUpdateSharedTdiHandles(Socket);

    /* The helper reads the caller's buffer: a bad one is WSAEFAULT */
    _SEH2_TRY
    {
        Errno = Socket->HelperData->WSHSetSocketInformation(Socket->HelperContext,
                                                            s,
                                                            Socket->TdiAddressHandle,
                                                            Socket->TdiConnectionHandle,
                                                            level,
                                                            optname,
                                                            (PCHAR)optval,
                                                            optlen);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Errno = WSAEFAULT;
    }
    _SEH2_END;
    if (lpErrno) *lpErrno = Errno;
    return (Errno == NO_ERROR) ? NO_ERROR : SOCKET_ERROR;
}

INT
WSPAPI
WSPSetSockOpt(
    IN  SOCKET s,
    IN  INT level,
    IN  INT optname,
    IN  CONST CHAR FAR* optval,
    IN  INT optlen,
    OUT LPINT lpErrno)
{
    PSOCKET_INFORMATION Socket;
    INT Ret;

    /* The body may use the socket until it returns, even if another
     * thread closes it meanwhile */
    Socket = GetSocketStructure(s);
    Ret = MsafdSetSockOpt(Socket, s, level, optname, optval, optlen, lpErrno);
    if (Socket)
        DereferenceSocket(Socket);
    return Ret;
}


/*
 * FUNCTION: Initialize service provider for a client
 * ARGUMENTS:
 *     wVersionRequested = Highest WinSock SPI version that the caller can use
 *     lpWSPData         = Address of WSPDATA structure to initialize
 *     lpProtocolInfo    = Pointer to structure that defines the desired protocol
 *     UpcallTable       = Pointer to upcall table of the WinSock DLL
 *     lpProcTable       = Address of procedure table to initialize
 * RETURNS:
 *     Status of operation
 */
_Must_inspect_result_
int
WSPAPI
WSPStartup(
    _In_ WORD wVersionRequested,
    _In_ LPWSPDATA lpWSPData,
    _In_ LPWSAPROTOCOL_INFOW lpProtocolInfo,
    _In_ WSPUPCALLTABLE UpcallTable,
    _Out_ LPWSPPROC_TABLE lpProcTable)
{
    NTSTATUS Status;

    if (((LOBYTE(wVersionRequested) == 2) && (HIBYTE(wVersionRequested) < 2)) ||
        (LOBYTE(wVersionRequested) < 2))
    {
        ERR("WSPStartup NOT SUPPORTED for version 0x%X\n", wVersionRequested);
        return WSAVERNOTSUPPORTED;
    }
    else
        Status = NO_ERROR;
    /* FIXME: Enable all cases of WSPStartup status */
    Upcalls = UpcallTable;

    if (Status == NO_ERROR)
    {
        lpProcTable->lpWSPAccept = WSPAccept;
        lpProcTable->lpWSPAddressToString = WSPAddressToString;
        lpProcTable->lpWSPAsyncSelect = WSPAsyncSelect;
        lpProcTable->lpWSPBind = WSPBind;
        lpProcTable->lpWSPCancelBlockingCall = WSPCancelBlockingCall;
        lpProcTable->lpWSPCleanup = WSPCleanup;
        lpProcTable->lpWSPCloseSocket = WSPCloseSocket;
        lpProcTable->lpWSPConnect = WSPConnect;
        lpProcTable->lpWSPDuplicateSocket = WSPDuplicateSocket;
        lpProcTable->lpWSPEnumNetworkEvents = WSPEnumNetworkEvents;
        lpProcTable->lpWSPEventSelect = WSPEventSelect;
        lpProcTable->lpWSPGetOverlappedResult = WSPGetOverlappedResult;
        lpProcTable->lpWSPGetPeerName = WSPGetPeerName;
        lpProcTable->lpWSPGetSockName = WSPGetSockName;
        lpProcTable->lpWSPGetSockOpt = WSPGetSockOpt;
        lpProcTable->lpWSPGetQOSByName = WSPGetQOSByName;
        lpProcTable->lpWSPIoctl = WSPIoctl;
        lpProcTable->lpWSPJoinLeaf = WSPJoinLeaf;
        lpProcTable->lpWSPListen = WSPListen;
        lpProcTable->lpWSPRecv = WSPRecv;
        lpProcTable->lpWSPRecvDisconnect = WSPRecvDisconnect;
        lpProcTable->lpWSPRecvFrom = WSPRecvFrom;
        lpProcTable->lpWSPSelect = WSPSelect;
        lpProcTable->lpWSPSend = WSPSend;
        lpProcTable->lpWSPSendDisconnect = WSPSendDisconnect;
        lpProcTable->lpWSPSendTo = WSPSendTo;
        lpProcTable->lpWSPSetSockOpt = WSPSetSockOpt;
        lpProcTable->lpWSPShutdown = WSPShutdown;
        lpProcTable->lpWSPSocket = WSPSocket;
        lpProcTable->lpWSPStringToAddress = WSPStringToAddress;
        lpWSPData->wVersion     = MAKEWORD(2, 2);
        lpWSPData->wHighVersion = MAKEWORD(2, 2);
        /* Save CatalogEntryId for all upcalls */
        CatalogEntryId = lpProtocolInfo->dwCatalogEntryId;
    }

    TRACE("Status (%d).\n", Status);
    return Status;
}


INT
WSPAPI
WSPAddressToString(IN LPSOCKADDR lpsaAddress,
                   IN DWORD dwAddressLength,
                   IN LPWSAPROTOCOL_INFOW lpProtocolInfo,
                   OUT LPWSTR lpszAddressString,
                   IN OUT LPDWORD lpdwAddressStringLength,
                   OUT LPINT lpErrno)
{
    SIZE_T size;
    WCHAR buffer[54]; /* 32 digits + 7':' + '[' + '%" + 5 digits + ']:' + 5 digits + '\0' */
    WCHAR *p;

    if (!lpsaAddress || !lpszAddressString || !lpdwAddressStringLength)
    {
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    switch (lpsaAddress->sa_family)
    {
        case AF_INET:
            if (dwAddressLength < sizeof(SOCKADDR_IN))
            {
                if (lpErrno) *lpErrno = WSAEINVAL;
                return SOCKET_ERROR;
            }
            _swprintf(buffer,
                      L"%u.%u.%u.%u:%u",
                      (unsigned int)(ntohl(((SOCKADDR_IN *)lpsaAddress)->sin_addr.s_addr) >> 24 & 0xff),
                      (unsigned int)(ntohl(((SOCKADDR_IN *)lpsaAddress)->sin_addr.s_addr) >> 16 & 0xff),
                      (unsigned int)(ntohl(((SOCKADDR_IN *)lpsaAddress)->sin_addr.s_addr) >> 8 & 0xff),
                      (unsigned int)(ntohl(((SOCKADDR_IN *)lpsaAddress)->sin_addr.s_addr) & 0xff),
                      ntohs(((SOCKADDR_IN *)lpsaAddress)->sin_port));

            p = wcschr(buffer, L':');
            if (!((SOCKADDR_IN *)lpsaAddress)->sin_port)
            {
                *p = 0;
            }
            break;
        default:
            if (lpErrno) *lpErrno = WSAEINVAL;
            return SOCKET_ERROR;
    }

    size = wcslen(buffer) + 1;

    if (*lpdwAddressStringLength < size)
    {
        *lpdwAddressStringLength = size;
        if (lpErrno) *lpErrno = WSAEFAULT;
        return SOCKET_ERROR;
    }

    *lpdwAddressStringLength = size;
    wcscpy(lpszAddressString, buffer);
    return 0;
}

INT
WSPAPI
WSPStringToAddress(IN LPWSTR AddressString,
                   IN INT AddressFamily,
                   IN LPWSAPROTOCOL_INFOW lpProtocolInfo,
                   OUT LPSOCKADDR lpAddress,
                   IN OUT LPINT lpAddressLength,
                   OUT LPINT lpErrno)
{
    int numdots = 0;
    USHORT port;
    LONG inetaddr = 0, ip_part;
    LPWSTR *bp = NULL;
    SOCKADDR_IN *sockaddr;

    if (!lpAddressLength || !lpAddress || !AddressString)
    {
        if (lpErrno) *lpErrno = WSAEINVAL;
        return SOCKET_ERROR;
    }

    sockaddr = (SOCKADDR_IN *)lpAddress;

    /* Set right address family */
    if (lpProtocolInfo != NULL)
    {
        sockaddr->sin_family = lpProtocolInfo->iAddressFamily;
    }
    else
    {
        sockaddr->sin_family = AddressFamily;
    }

    /* Report size */
    if (AddressFamily == AF_INET)
    {
        if (*lpAddressLength < (INT)sizeof(SOCKADDR_IN))
        {
            if (lpErrno) *lpErrno = WSAEFAULT;
        }
        else
        {
            // translate ip string to ip

            /* Get ip number */
            bp = &AddressString;
            inetaddr = 0;

            while (*bp < &AddressString[wcslen(AddressString)])
            {
                ip_part = wcstol(*bp, bp, 10);
                /* ip part number should be in range 0-255 */
                if (ip_part < 0 || ip_part > 255)
                {
                    if (lpErrno) *lpErrno = WSAEINVAL;
                    return SOCKET_ERROR;
                }
                inetaddr = (inetaddr << 8) + ip_part;
                /* we end on string end or port separator */
                if ((*bp)[0] == 0 || (*bp)[0] == L':')
                    break;
                /* ip parts are dot separated. verify it */
                if ((*bp)[0] != L'.')
                {
                    if (lpErrno) *lpErrno = WSAEINVAL;
                    return SOCKET_ERROR;
                }
                /* count the dots */
                numdots++;
                /* move over the dot to next ip part */
                (*bp)++;
            }

            /* check dots count */
            if (numdots != 3)
            {
                if (lpErrno) *lpErrno = WSAEINVAL;
                return SOCKET_ERROR;
            }

            /* Get port number */
            if ((*bp)[0] == L':')
            {
                /* move over the column to port part */
                (*bp)++;
                /* next char should be numeric */
                if ((*bp)[0] < L'0' || (*bp)[0] > L'9')
                {
                    if (lpErrno) *lpErrno = WSAEINVAL;
                    return SOCKET_ERROR;
                }
                port = wcstol(*bp, bp, 10);
            }
            else
            {
                port = 0;
            }

            if (lpErrno) *lpErrno = NO_ERROR;
            /* rest sockaddr.sin_addr.s_addr
            for we need to be sure it is zero when we come to while */
            *lpAddressLength = sizeof(*sockaddr);
            memset(lpAddress, 0, sizeof(*sockaddr));
            sockaddr->sin_family = AF_INET;
            sockaddr->sin_addr.s_addr = inetaddr;
            sockaddr->sin_port = port;
        }
    }

    if (lpErrno && !*lpErrno)
    {
        return 0;
    }

    return SOCKET_ERROR;
}

/*
 * FUNCTION: Cleans up service provider for a client
 * ARGUMENTS:
 *     lpErrno = Address of buffer for error information
 * RETURNS:
 *     0 if successful, or SOCKET_ERROR if not
 */
INT
WSPAPI
WSPCleanup(OUT LPINT lpErrno)

{
    TRACE("Leaving.\n");

    if (lpErrno) *lpErrno = NO_ERROR;

    return 0;
}

static
VOID
NTAPI
MsafdInfoAPC(
    _In_ PVOID ApcContext,
    _In_ PIO_STATUS_BLOCK IoStatusBlock,
    _In_ ULONG Reserved)
{
    PMSAFD_INFO_APC_CONTEXT Context = ApcContext;

    TRACE("MsafdInfoAPC(%p %lx %lx)\n", ApcContext, IoStatusBlock->Status, IoStatusBlock->Information);

    if (Context->lpCompletionRoutine)
    {
        Context->lpCompletionRoutine(TranslateNtStatusError(IoStatusBlock->Status),
                                     (DWORD)IoStatusBlock->Information,
                                     Context->lpOverlapped,
                                     0);
    }

    /* Free IOCTL buffer */
    HeapFree(GlobalHeap, 0, Context->lpInfoData);

    HeapFree(GlobalHeap, 0, ApcContext);
}

int
GetSocketInformation(PSOCKET_INFORMATION Socket,
                     ULONG AfdInformationClass,
                     PBOOLEAN Boolean OPTIONAL,
                     PULONG Ulong OPTIONAL,
                     PLARGE_INTEGER LargeInteger OPTIONAL,
                     LPWSAOVERLAPPED Overlapped OPTIONAL,
                     LPWSAOVERLAPPED_COMPLETION_ROUTINE CompletionRoutine OPTIONAL)
{
    PIO_STATUS_BLOCK        IOSB;
    IO_STATUS_BLOCK         DummyIOSB;
    PAFD_INFO               InfoData;
    NTSTATUS                Status;
    PMSAFD_INFO_APC_CONTEXT APCContext;
    PIO_APC_ROUTINE         APCFunction;
    HANDLE                  Event = NULL;
    HANDLE                  SockEvent;

    InfoData = HeapAlloc(GlobalHeap, 0, sizeof(*InfoData));
    if (!InfoData)
        return WSAENOBUFS;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
    {
        HeapFree(GlobalHeap, 0, InfoData);
        return TranslateNtStatusError(Status);
    }

    /* Set Info Class */
    InfoData->InformationClass = AfdInformationClass;

    /* Verify if we should use APC */
    if (!Overlapped)
    {
        /* Not using Overlapped structure, so use normal blocking on event */
        APCContext = NULL;
        APCFunction = NULL;
        Event = SockEvent;
        IOSB = &DummyIOSB;
    }
    else
    {
        /* Overlapped request for non overlapped opened socket */
        if ((Socket->SharedData->CreateFlags & SO_SYNCHRONOUS_NONALERT) != 0)
        {
            TRACE("Opened without flag WSA_FLAG_OVERLAPPED. Do nothing.\n");
            NtClose(SockEvent);
            HeapFree(GlobalHeap, 0, InfoData);
            return NO_ERROR;
        }

        APCContext = HeapAlloc(GlobalHeap, 0, sizeof(*APCContext));
        if (!APCContext)
        {
            ERR("Not enough memory for APC Context\n");
            NtClose(SockEvent);
            HeapFree(GlobalHeap, 0, InfoData);
            return WSAENOBUFS;
        }
        APCContext->lpCompletionRoutine = CompletionRoutine;
        APCContext->lpOverlapped = Overlapped;
        APCContext->lpInfoData = InfoData;
        APCFunction = &MsafdInfoAPC;
        MsafdStayLoaded();

        if (!CompletionRoutine)
            Event = Overlapped->hEvent;

        IOSB = (PIO_STATUS_BLOCK)&Overlapped->Internal;
    }

    IOSB->Status = STATUS_PENDING;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   Event,
                                   APCFunction,
                                   APCContext,
                                   IOSB,
                                   IOCTL_AFD_GET_INFO,
                                   InfoData,
                                   sizeof(*InfoData),
                                   InfoData,
                                   sizeof(*InfoData));

    /* Wait for completion if not overlapped */
    if (!Overlapped && Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB->Status;
    }

    TRACE("Status %lx\n", Status);

    if (Status == STATUS_SUCCESS)
    {
        /* Return Information */
        if (Ulong != NULL)
        {
            *Ulong = InfoData->Information.Ulong;
        }
        if (LargeInteger != NULL)
        {
            *LargeInteger = InfoData->Information.LargeInteger;
        }
        if (Boolean != NULL)
        {
            *Boolean = InfoData->Information.Boolean;
        }
    }

    NtClose(SockEvent);
    if (!APCFunction)
    {
        /* When using APC, this will be freed by the APC function */
        HeapFree(GlobalHeap, 0, InfoData);
    }
    else if (NT_ERROR(Status))
    {
        /* The request failed at once, so the APC does not run */
        HeapFree(GlobalHeap, 0, InfoData);
        HeapFree(GlobalHeap, 0, APCContext);
    }

    return TranslateNtStatusError(Status);
}


int
SetSocketInformation(PSOCKET_INFORMATION Socket,
                     ULONG AfdInformationClass,
                     PBOOLEAN Boolean OPTIONAL,
                     PULONG Ulong OPTIONAL,
                     PLARGE_INTEGER LargeInteger OPTIONAL,
                     LPWSAOVERLAPPED Overlapped OPTIONAL,
                     LPWSAOVERLAPPED_COMPLETION_ROUTINE CompletionRoutine OPTIONAL)
{
    PIO_STATUS_BLOCK        IOSB;
    IO_STATUS_BLOCK         DummyIOSB;
    PAFD_INFO               InfoData;
    NTSTATUS                Status;
    PMSAFD_INFO_APC_CONTEXT APCContext;
    PIO_APC_ROUTINE         APCFunction;
    HANDLE                  Event = NULL;
    HANDLE                  SockEvent;

    InfoData = HeapAlloc(GlobalHeap, 0, sizeof(*InfoData));
    if (!InfoData)
        return WSAENOBUFS;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);
    if (!NT_SUCCESS(Status))
    {
        HeapFree(GlobalHeap, 0, InfoData);
        return TranslateNtStatusError(Status);
    }

    /* Set Info Class */
    InfoData->InformationClass = AfdInformationClass;

    /* Set Information */
    if (Ulong != NULL)
    {
        InfoData->Information.Ulong = *Ulong;
    }
    if (LargeInteger != NULL)
    {
        InfoData->Information.LargeInteger = *LargeInteger;
    }
    if (Boolean != NULL)
    {
        InfoData->Information.Boolean = *Boolean;
    }

    /* Verify if we should use APC */
    if (!Overlapped)
    {
        /* Not using Overlapped structure, so use normal blocking on event */
        APCContext = NULL;
        APCFunction = NULL;
        Event = SockEvent;
        IOSB = &DummyIOSB;
    }
    else
    {
        /* Overlapped request for non overlapped opened socket */
        if ((Socket->SharedData->CreateFlags & SO_SYNCHRONOUS_NONALERT) != 0)
        {
            TRACE("Opened without flag WSA_FLAG_OVERLAPPED. Do nothing.\n");
            NtClose(SockEvent);
            HeapFree(GlobalHeap, 0, InfoData);
            return NO_ERROR;
        }

        APCContext = HeapAlloc(GlobalHeap, 0, sizeof(*APCContext));
        if (!APCContext)
        {
            ERR("Not enough memory for APC Context\n");
            NtClose(SockEvent);
            HeapFree(GlobalHeap, 0, InfoData);
            return WSAENOBUFS;
        }
        APCContext->lpCompletionRoutine = CompletionRoutine;
        APCContext->lpOverlapped = Overlapped;
        APCContext->lpInfoData = InfoData;
        APCFunction = &MsafdInfoAPC;
        MsafdStayLoaded();

        if (!CompletionRoutine)
            Event = Overlapped->hEvent;

        IOSB = (PIO_STATUS_BLOCK)&Overlapped->Internal;
    }

    IOSB->Status = STATUS_PENDING;

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   Event,
                                   APCFunction,
                                   APCContext,
                                   IOSB,
                                   IOCTL_AFD_SET_INFO,
                                   InfoData,
                                   sizeof(*InfoData),
                                   NULL,
                                   0);

    /* Wait for completion if not overlapped */
    if (!Overlapped && Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB->Status;
    }

    TRACE("Status %lx\n", Status);

    NtClose(SockEvent);
    if (!APCFunction)
    {
        /* When using APC, this will be freed by the APC function */
        HeapFree(GlobalHeap, 0, InfoData);
    }
    else if (NT_ERROR(Status))
    {
        /* The request failed at once, so the APC does not run */
        HeapFree(GlobalHeap, 0, InfoData);
        HeapFree(GlobalHeap, 0, APCContext);
    }

    return TranslateNtStatusError(Status);
}

/*
 * A socket structure is referenced by the process socket list from WSPSocket()
 * until WSPCloseSocket() takes it off the list, by every call that looked it
 * up, and by every request that completes asynchronously with it.  Whoever
 * drops the last reference frees it, so a call racing a closesocket() on
 * another thread keeps using valid memory and fails on the closed handle.
 */
PSOCKET_INFORMATION
GetSocketStructure(SOCKET Handle)
{
    PSOCKET_INFORMATION CurrentSocket;

    EnterCriticalSection(&SocketListLock);

    CurrentSocket = SocketListHead;
    while (CurrentSocket)
    {
        if (CurrentSocket->Handle == Handle)
        {
            ReferenceSocket(CurrentSocket);
            LeaveCriticalSection(&SocketListLock);
            return CurrentSocket;
        }

        CurrentSocket = CurrentSocket->NextSocket;
    }

    LeaveCriticalSection(&SocketListLock);

    return NULL;
}

VOID
ReferenceSocket(PSOCKET_INFORMATION Socket)
{
    LONG References;

    /* Only a holder of a reference may take another one */
    References = InterlockedIncrement(&Socket->RefCount);
    ASSERT(References > 1);
    UNREFERENCED_PARAMETER(References);
}

VOID
DereferenceSocket(PSOCKET_INFORMATION Socket)
{
    LONG References;

    References = InterlockedDecrement(&Socket->RefCount);
    ASSERT(References >= 0);
    if (References != 0)
        return;

    /* Off the list since WSPCloseSocket(), and nothing uses it any more */
    ASSERT(Socket->Closing);

    if (Socket->SharedDataHandle != INVALID_HANDLE_VALUE)
    {
        /* A duplicated socket: other processes share the mapping */
        UnmapViewOfFile(Socket->SharedData);
        NtClose(Socket->SharedDataHandle);
    }
    if (Socket->HeapSharedData)
        HeapFree(GlobalHeap, 0, Socket->HeapSharedData);
    DeleteCriticalSection(&Socket->Lock);
    HeapFree(GlobalHeap, 0, Socket);
}

/* A WSPCloseSocket() that fails leaves the socket open */
VOID
SockAbandonClose(PSOCKET_INFORMATION Socket)
{
    EnterCriticalSection(&SocketListLock);
    ASSERT(Socket->Closing);
    Socket->Closing = FALSE;
    LeaveCriticalSection(&SocketListLock);
    DereferenceSocket(Socket);
}

/* Gives AFD the socket's context: its shared data, addresses, and the
 * helper's context, which follows them */
int CreateContext(PSOCKET_INFORMATION Socket)
{
    IO_STATUS_BLOCK     IOSB;
    PSOCKET_CONTEXT     ContextData;
    NTSTATUS            Status;
    HANDLE              SockEvent;
    INT                 HelperLength = 0;
    INT                 Errno;

    /* How large the helper's context is, if it hands it out */
    Errno = Socket->HelperData->WSHGetSocketInformation(Socket->HelperContext,
                                                        Socket->Handle,
                                                        Socket->TdiAddressHandle,
                                                        Socket->TdiConnectionHandle,
                                                        SOL_INTERNAL,
                                                        SO_CONTEXT,
                                                        NULL,
                                                        &HelperLength);
    if (Errno != NO_ERROR || HelperLength < 0)
        HelperLength = 0;

    ContextData = HeapAlloc(GlobalHeap, HEAP_ZERO_MEMORY, sizeof(*ContextData) + HelperLength);
    if (!ContextData)
        return SOCKET_ERROR;

    Status = NtCreateEvent(&SockEvent,
                           EVENT_ALL_ACCESS,
                           NULL,
                           SynchronizationEvent,
                           FALSE);

    if( !NT_SUCCESS(Status) )
    {
        HeapFree(GlobalHeap, 0, ContextData);
        return SOCKET_ERROR;
    }

    /* Create Context */
    ContextData->SharedData = *Socket->SharedData;
    RtlCopyMemory (&ContextData->LocalAddress,
                   Socket->LocalAddress,
                   sizeof(ContextData->LocalAddress));
    RtlCopyMemory (&ContextData->RemoteAddress,
                   Socket->RemoteAddress,
                   sizeof(ContextData->RemoteAddress));
    if (HelperLength &&
        Socket->HelperData->WSHGetSocketInformation(Socket->HelperContext,
                                                    Socket->Handle,
                                                    Socket->TdiAddressHandle,
                                                    Socket->TdiConnectionHandle,
                                                    SOL_INTERNAL,
                                                    SO_CONTEXT,
                                                    (PCHAR)(ContextData + 1),
                                                    &HelperLength) == NO_ERROR)
    {
        ContextData->SizeOfHelperData = HelperLength;
    }

    /* Send IOCTL */
    Status = NtDeviceIoControlFile((HANDLE)Socket->Handle,
                                   SockEvent,
                                   NULL,
                                   NULL,
                                   &IOSB,
                                   IOCTL_AFD_SET_CONTEXT,
                                   ContextData,
                                   sizeof(*ContextData) + ContextData->SizeOfHelperData,
                                   NULL,
                                   0);

    /* Wait for Completion */
    if (Status == STATUS_PENDING)
    {
        MsafdWaitForAlert(SockEvent);
        Status = IOSB.Status;
    }

    NtClose( SockEvent );
    HeapFree(GlobalHeap, 0, ContextData);

    return Status == STATUS_SUCCESS ? NO_ERROR : SOCKET_ERROR;
}

BOOLEAN SockCreateOrReferenceAsyncThread(VOID)
{
    HANDLE hAsyncThread;
    DWORD AsyncThreadId;
    HMODULE hModule;
    OBJECT_HANDLE_FLAG_INFORMATION HandleFlags;
    NTSTATUS Status;

    /* Check if the Thread Already Exists */
    if (SockAsyncThreadRefCount)
    {
        ASSERT(SockAsyncCompletionPort);
        return TRUE;
    }

    /* Create the Completion Port */
    if (!SockAsyncCompletionPort)
    {
        Status = NtCreateIoCompletion(&SockAsyncCompletionPort,
                                      IO_COMPLETION_ALL_ACCESS,
                                      NULL,
                                      2); // Allow 2 threads only
        if (!NT_SUCCESS(Status))
        {
             ERR("Failed to create completion port: 0x%08x\n", Status);
             return FALSE;
        }
        /* Protect Handle */
        HandleFlags.ProtectFromClose = TRUE;
        HandleFlags.Inherit = FALSE;
        Status = NtSetInformationObject(SockAsyncCompletionPort,
                                        ObjectHandleFlagInformation,
                                        &HandleFlags,
                                        sizeof(HandleFlags));
    }

    /*
     * The thread needs this DLL as long as it runs: WSACleanup() unloads the
     * provider, and the requests that end with the last socket still wake the
     * thread up afterwards.
     */
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            (LPCWSTR)SockAsyncThread,
                            &hModule))
    {
        ERR("Failed to reference the DLL: %lu\n", GetLastError());
        return FALSE;
    }

    /* Create the Async Thread */
    hAsyncThread = CreateThread(NULL,
                                0,
                                SockAsyncThread,
                                hModule,
                                0,
                                &AsyncThreadId);

    if (!hAsyncThread)
    {
        ERR("Failed to create the thread: %lu\n", GetLastError());
        FreeLibrary(hModule);
        return FALSE;
    }

    /* Close the Handle */
    NtClose(hAsyncThread);

    /* Increase the Reference Count */
    SockAsyncThreadRefCount++;
    return TRUE;
}

ULONG
NTAPI
SockAsyncThread(PVOID ThreadParam)
{
    PVOID AsyncContext;
    PASYNC_COMPLETION_ROUTINE AsyncCompletionRoutine;
    IO_STATUS_BLOCK IOSB;
    NTSTATUS Status;

    /* Make the Thread Higher Priority */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);

    /* Do a KQUEUE/WorkItem Style Loop, thanks to IoCompletion Ports */
    do
    {
        Status =  NtRemoveIoCompletion (SockAsyncCompletionPort,
                                        (PVOID*)&AsyncCompletionRoutine,
                                        &AsyncContext,
                                        &IOSB,
                                        NULL);
        /* Call the Async Function */
        if (NT_SUCCESS(Status))
        {
            (*AsyncCompletionRoutine)(AsyncContext, &IOSB);
        }
        else
        {
            /* It Failed, sleep for a second */
            Sleep(1000);
        }
    } while ((Status != STATUS_TIMEOUT));

    /* The Thread has Ended */
    FreeLibraryAndExitThread(ThreadParam, 0);
    return 0;
}

BOOLEAN SockGetAsyncSelectHelperAfdHandle(VOID)
{
    UNICODE_STRING AfdHelper;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoSb;
    FILE_COMPLETION_INFORMATION CompletionInfo;
    OBJECT_HANDLE_FLAG_INFORMATION HandleFlags;

    /* First, make sure we're not already initialized */
    if (SockAsyncHelperAfdHandle)
    {
        return TRUE;
    }

    /* Set up Handle Name and Object */
    RtlInitUnicodeString(&AfdHelper, L"\\Device\\Afd\\AsyncSelectHlp" );
                         InitializeObjectAttributes(&ObjectAttributes,
                         &AfdHelper,
                         OBJ_INHERIT | OBJ_CASE_INSENSITIVE,
                         NULL,
                         NULL);

    /* Open the Handle to AFD */
    NtCreateFile(&SockAsyncHelperAfdHandle,
                 GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE,
                 &ObjectAttributes,
                 &IoSb,
                 NULL,
                 0,
                 FILE_SHARE_READ | FILE_SHARE_WRITE,
                 FILE_OPEN_IF,
                 0,
                 NULL,
                 0);

    /*
     * Now Set up the Completion Port Information
     * This means that whenever a Poll is finished, the routine will be executed
     */
    CompletionInfo.Port = SockAsyncCompletionPort;
    CompletionInfo.Key = SockAsyncSelectCompletionRoutine;
    NtSetInformationFile(SockAsyncHelperAfdHandle,
                         &IoSb,
                         &CompletionInfo,
                         sizeof(CompletionInfo),
                         FileCompletionInformation);


    /* Protect the Handle */
    HandleFlags.ProtectFromClose = TRUE;
    HandleFlags.Inherit = FALSE;
    NtSetInformationObject(SockAsyncCompletionPort,
                           ObjectHandleFlagInformation,
                           &HandleFlags,
                           sizeof(HandleFlags));


    /* Set this variable to true so that Send/Recv/Accept will know wether to renable disabled events */
    SockAsyncSelectCalled = TRUE;
    return TRUE;
}

/* An async select request holds a reference on its socket until it ends */
static
VOID
SockFreeAsyncData(PASYNC_DATA AsyncData)
{
    DereferenceSocket(AsyncData->ParentSocket);
    HeapFree(GetProcessHeap(), 0, AsyncData);
}

/* Reports an event to the window of the socket, and disables it until
 * SockReenableAsyncSelectEvent(). It is disabled before the message is posted:
 * the program can handle the message, and enable the event again, before
 * lpWPUPostMessage() returns. */
static
VOID
SockPostAsyncSelectMessage(
    _In_ PSOCKET_INFORMATION Socket,
    _In_ LONG Event)
{
    HWND hWnd = NULL;
    UINT wMsg = 0;
    BOOL Post = FALSE;

    EnterCriticalSection(&Socket->Lock);
    if ((Socket->SharedData->AsyncEvents & Event) &&
        !(Socket->SharedData->AsyncDisabledEvents & Event))
    {
        Socket->SharedData->AsyncDisabledEvents |= Event;
        hWnd = Socket->SharedData->hWnd;
        wMsg = Socket->SharedData->wMsg;
        Post = TRUE;
    }
    LeaveCriticalSection(&Socket->Lock);

    if (Post)
        (Upcalls.lpWPUPostMessage)(hWnd, wMsg, Socket->Handle, WSAMAKESELECTREPLY(Event, 0));
}

VOID SockAsyncSelectCompletionRoutine(PVOID Context, PIO_STATUS_BLOCK IoStatusBlock)
{

    PASYNC_DATA AsyncData = Context;
    PSOCKET_INFORMATION Socket;
    ULONG x;

    /* Get the Socket */
    Socket = AsyncData->ParentSocket;

    /* Check if the Sequence  Number Changed behind our back */
    if (AsyncData->SequenceNumber != Socket->SharedData->SequenceNumber )
    {
        SockFreeAsyncData(AsyncData);
        return;
    }

    /* Check we were manually called b/c of a failure */
    if (!NT_SUCCESS(IoStatusBlock->Status))
    {
        /* FIXME: Perform Upcall */
        SockFreeAsyncData(AsyncData);
        return;
    }

    for (x = 1; x; x<<=1)
    {
        switch (AsyncData->AsyncSelectInfo.Handles[0].Events & x)
        {
            case AFD_EVENT_RECEIVE:
                /* Until the next recv() */
                SockPostAsyncSelectMessage(Socket, FD_READ);
                break;

            case AFD_EVENT_OOB_RECEIVE:
                /* Until the next recv() */
                SockPostAsyncSelectMessage(Socket, FD_OOB);
                break;

            case AFD_EVENT_SEND:
                /* Until the next send() */
                SockPostAsyncSelectMessage(Socket, FD_WRITE);
                break;

            /* FIXME: THIS IS NOT RIGHT!!! HACK HACK HACK! */
            case AFD_EVENT_CONNECT:
            case AFD_EVENT_CONNECT_FAIL:
                SockPostAsyncSelectMessage(Socket, FD_CONNECT);
                break;

            case AFD_EVENT_ACCEPT:
                /* Until the next accept() */
                SockPostAsyncSelectMessage(Socket, FD_ACCEPT);
                break;

            case AFD_EVENT_DISCONNECT:
            case AFD_EVENT_ABORT:
            case AFD_EVENT_CLOSE:
                /* For good */
                SockPostAsyncSelectMessage(Socket, FD_CLOSE);
                break;

            /* FIXME: Support QOS */
        }
    }

    /* Check if there are any events left for us to check */
    if ((Socket->SharedData->AsyncEvents & (~Socket->SharedData->AsyncDisabledEvents)) == 0 )
    {
        SockFreeAsyncData(AsyncData);
        return;
    }

    /* Keep Polling */
    SockProcessAsyncSelect(Socket, AsyncData);
    return;
}

VOID SockProcessAsyncSelect(PSOCKET_INFORMATION Socket, PASYNC_DATA AsyncData)
{

    ULONG lNetworkEvents;
    NTSTATUS Status;

    /* Set up the Async Data Event Info */
    AsyncData->AsyncSelectInfo.Timeout.HighPart = 0x7FFFFFFF;
    AsyncData->AsyncSelectInfo.Timeout.LowPart = 0xFFFFFFFF;
    AsyncData->AsyncSelectInfo.HandleCount = 1;
    AsyncData->AsyncSelectInfo.Exclusive = TRUE;
    AsyncData->AsyncSelectInfo.Handles[0].Handle = Socket->Handle;
    AsyncData->AsyncSelectInfo.Handles[0].Events = 0;

    /* Remove unwanted events */
    lNetworkEvents = Socket->SharedData->AsyncEvents & (~Socket->SharedData->AsyncDisabledEvents);

    /* Set Events to wait for */
    if (lNetworkEvents & FD_READ)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_RECEIVE;
    }

    if (lNetworkEvents & FD_WRITE)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_SEND;
    }

    if (lNetworkEvents & FD_OOB)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_OOB_RECEIVE;
    }

    if (lNetworkEvents & FD_ACCEPT)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_ACCEPT;
    }

    /* FIXME: THIS IS NOT RIGHT!!! HACK HACK HACK! */
    if (lNetworkEvents & FD_CONNECT)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_CONNECT | AFD_EVENT_CONNECT_FAIL;
    }

    if (lNetworkEvents & FD_CLOSE)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_DISCONNECT | AFD_EVENT_ABORT | AFD_EVENT_CLOSE;
    }

    if (lNetworkEvents & FD_QOS)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_QOS;
    }

    if (lNetworkEvents & FD_GROUP_QOS)
    {
        AsyncData->AsyncSelectInfo.Handles[0].Events |= AFD_EVENT_GROUP_QOS;
    }

    /* Send IOCTL */
    Status = NtDeviceIoControlFile (SockAsyncHelperAfdHandle,
                                    NULL,
                                    NULL,
                                    AsyncData,
                                    &AsyncData->IoStatusBlock,
                                    IOCTL_AFD_SELECT,
                                    &AsyncData->AsyncSelectInfo,
                                    sizeof(AsyncData->AsyncSelectInfo),
                                    &AsyncData->AsyncSelectInfo,
                                    sizeof(AsyncData->AsyncSelectInfo));

    /* I/O Manager Won't call the completion routine, let's do it manually */
    if (NT_SUCCESS(Status))
    {
        return;
    }
    else
    {
        AsyncData->IoStatusBlock.Status = Status;
        SockAsyncSelectCompletionRoutine(AsyncData, &AsyncData->IoStatusBlock);
    }
}

VOID SockProcessQueuedAsyncSelect(PVOID Context, PIO_STATUS_BLOCK IoStatusBlock)
{
    PASYNC_DATA AsyncData = Context;
    BOOL FreeContext = TRUE;
    PSOCKET_INFORMATION Socket;

    /* Get the Socket */
    Socket = AsyncData->ParentSocket;

    /* If someone closed it, stop the function */
    if (Socket->SharedData->State != SocketClosed)
    {
        /* Check if the Sequence Number changed by now, in which case quit */
        if (AsyncData->SequenceNumber == Socket->SharedData->SequenceNumber)
        {
            /* Do the actual select, if needed */
            if ((Socket->SharedData->AsyncEvents & (~Socket->SharedData->AsyncDisabledEvents)))
            {
                SockProcessAsyncSelect(Socket, AsyncData);
                FreeContext = FALSE;
            }
        }
    }

    /* Free the Context */
    if (FreeContext)
    {
        SockFreeAsyncData(AsyncData);
    }

    return;
}

VOID
SockReenableAsyncSelectEvent (IN PSOCKET_INFORMATION Socket,
                              IN ULONG Event)
{
    PASYNC_DATA AsyncData;
    BOOL Poll;

    /* Re-enable the event if it is disabled */
    EnterCriticalSection(&Socket->Lock);
    Poll = (Socket->SharedData->AsyncDisabledEvents & Event) != 0;
    if (Poll)
    {
        Socket->SharedData->AsyncDisabledEvents &= ~Event;
        Poll = (Socket->SharedData->AsyncEvents & ~Socket->SharedData->AsyncDisabledEvents) != 0;
    }
    LeaveCriticalSection(&Socket->Lock);

    /* Return if no more events are being polled */
    if (!Poll)
        return;

    /* Wait on new events */
    AsyncData = HeapAlloc(GetProcessHeap(), 0, sizeof(ASYNC_DATA));
    if (!AsyncData) return;

    /* Create the Asynch Thread if Needed */
    SockCreateOrReferenceAsyncThread();

    /* Set up the Async Data */
    ReferenceSocket(Socket);
    AsyncData->ParentSocket = Socket;

    /* Increase the sequence number to stop anything else */
    EnterCriticalSection(&Socket->Lock);
    AsyncData->SequenceNumber = ++Socket->SharedData->SequenceNumber;
    LeaveCriticalSection(&Socket->Lock);

    /* Begin Async Select by using I/O Completion */
    NtSetIoCompletion(SockAsyncCompletionPort,
                     (PVOID)&SockProcessQueuedAsyncSelect,
                     AsyncData,
                     0,
                     0);

    /* All done */
    return;
}

BOOL
WINAPI
DllMain(HANDLE hInstDll,
        ULONG dwReason,
        PVOID Reserved)
{

    switch (dwReason)
    {
    case DLL_PROCESS_ATTACH:

        TRACE("Loading MSAFD.DLL \n");

        /* Don't need thread attach notifications
        so disable them to improve performance */
        DisableThreadLibraryCalls(hInstDll);

        /* List of DLL Helpers */
        InitializeListHead(&SockHelpersListHead);

        /* Heap to use when allocating */
        GlobalHeap = GetProcessHeap();

        /* Initialize the lock that protects our socket list */
        InitializeCriticalSection(&SocketListLock);

        TRACE("MSAFD.DLL has been loaded\n");

        break;

    case DLL_THREAD_ATTACH:
        break;

    case DLL_THREAD_DETACH:
        break;

    case DLL_PROCESS_DETACH:

        /* Delete the socket list lock */
        DeleteCriticalSection(&SocketListLock);

        break;
    }

    TRACE("DllMain of msafd.dll (leaving)\n");

    return TRUE;
}

/* EOF */
