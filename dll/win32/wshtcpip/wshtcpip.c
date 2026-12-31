/*
 * COPYRIGHT:   See COPYING in the top level directory
 * PROJECT:     ReactOS WinSock Helper DLL for TCP/IP
 * FILE:        wshtcpip.c
 * PURPOSE:     DLL entry
 * PROGRAMMERS: Casper S. Hornstrup (chorns@users.sourceforge.net)
 * REVISIONS:
 *   CSH 01/09-2000 Created
 */
#include "wshtcpip.h"
#define NDEBUG
#include <debug.h>

static
PTCP_REQUEST_SET_INFORMATION_EX
AllocateRequest(
    _In_ PSOCKET_CONTEXT Context,
    _In_ ULONG Type,
    _In_ ULONG Id,
    _In_reads_bytes_(Length) const VOID *Value,
    _In_ ULONG Length);

static
INT
SendOrQueueRequest(
    _In_ PSOCKET_CONTEXT Context,
    _In_ PTCP_REQUEST_SET_INFORMATION_EX Info,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle);

static
INT
SetOption(
    _In_ PSOCKET_CONTEXT Context,
    _In_ SOCKET_OPTION_SLOT Slot,
    _In_reads_bytes_(Length) const VOID *Value,
    _In_ ULONG Length,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle);

/* What TCP/IP calls the option of each slot */
static const struct
{
    ULONG Type;
    ULONG Id;
} OptionIds[OptionSlotCount] =
{
    { INFO_TYPE_CONNECTION,     TCP_SOCKET_KEEPALIVE },      /* OptionKeepAlive */
    { INFO_TYPE_CONNECTION,     TCP_SOCKET_KEEPALIVEVALS },  /* OptionKeepAliveValues */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_TTL },             /* OptionTtl */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_IP_DONTFRAGMENT }, /* OptionDontFragment */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_IP_HDRINCL },      /* OptionHeaderInclude */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_IP_UCASTIF },      /* OptionUnicastIf */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_MCASTTTL },        /* OptionMulticastTtl */
    { INFO_TYPE_ADDRESS_OBJECT, AO_OPTION_MCASTLOOP },       /* OptionMulticastLoop */
    { INFO_TYPE_CONNECTION,     TCP_SOCKET_NODELAY },        /* OptionNoDelay */
};

/* The value an integer option is set to: a DWORD of 4 bytes or more, the
 * first byte of anything shorter (Wine's test_optsize() on Windows) */
static
DWORD
ReadIntOption(
    _In_reads_bytes_(OptionLength) const CHAR *OptionValue,
    _In_ INT OptionLength)
{
    if (OptionLength >= (INT)sizeof(DWORD))
        return *(const DWORD UNALIGNED *)OptionValue;

    return *(const UCHAR *)OptionValue;
}

/* Answers an integer option: as a DWORD into 4 bytes or more, as a byte
 * into less (Wine's test_optsize() on Windows) */
static
INT
WriteIntOption(
    _In_ DWORD Value,
    _Out_writes_bytes_(*OptionLength) PCHAR OptionValue,
    _Inout_ LPINT OptionLength)
{
    if (*OptionLength >= (INT)sizeof(DWORD))
    {
        *(DWORD UNALIGNED *)OptionValue = Value;
        *OptionLength = sizeof(DWORD);
        return NO_ERROR;
    }
    if (*OptionLength < (INT)sizeof(UCHAR))
        return WSAEFAULT;

    *(PUCHAR)OptionValue = (UCHAR)Value;
    *OptionLength = sizeof(UCHAR);
    return NO_ERROR;
}

/* Answers a BOOLEAN option, which is one byte into a buffer of any length
 * but 0 (Wine's test_optsize() on Windows) */
static
INT
WriteBooleanOption(
    _In_ BOOLEAN Value,
    _Out_writes_bytes_(*OptionLength) PCHAR OptionValue,
    _Inout_ LPINT OptionLength)
{
    if (*OptionLength < (INT)sizeof(BOOLEAN))
        return WSAEFAULT;

    *(PBOOLEAN)OptionValue = Value;
    *OptionLength = sizeof(BOOLEAN);
    return NO_ERROR;
}

/* What the option of Slot was last set to on TCP/IP, a ULONG; Default if
 * it has not been */
static
DWORD
GetUlongOption(
    _In_ PSOCKET_CONTEXT Context,
    _In_ SOCKET_OPTION_SLOT Slot,
    _In_ DWORD Default)
{
    PSOCKET_OPTION Option = &Context->Options[Slot];

    if (Option->Length < sizeof(ULONG))
        return Default;

    return *(PULONG)Option->Value;
}

BOOL
EXPORT
DllMain(HANDLE hInstDll,
        ULONG dwReason,
        PVOID Reserved)
{
    DPRINT("DllMain of wshtcpip.dll\n");

    switch (dwReason) {
    case DLL_PROCESS_ATTACH:
        /* Don't need thread attach notifications
           so disable them to improve performance */
        DisableThreadLibraryCalls(hInstDll);
        break;

    case DLL_THREAD_ATTACH:
        break;

    case DLL_THREAD_DETACH:
        break;

    case DLL_PROCESS_DETACH:
        break;
    }
    return TRUE;
}


INT
EXPORT
WSHAddressToString(
    IN      LPSOCKADDR Address,
    IN      INT AddressLength,
    IN      LPWSAPROTOCOL_INFOW ProtocolInfo    OPTIONAL,
    OUT     LPWSTR AddressString,
    IN OUT  LPDWORD AddressStringLength)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}


INT
EXPORT
WSHEnumProtocols(
    IN      LPINT lpiProtocols  OPTIONAL,
    IN      LPWSTR lpTransportKeyName,
    IN OUT  LPVOID lpProtocolBuffer,
    IN OUT  LPDWORD lpdwBufferLength)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}


INT
EXPORT
WSHGetBroadcastSockaddr(
    IN  PVOID HelperDllSocketContext,
    OUT PSOCKADDR Sockaddr,
    OUT PINT SockaddrLength)
{
    INT Size = 2 * sizeof(UINT);

    if (*SockaddrLength < Size)
    {
        DPRINT1("Socket address length too small: %d\n", *SockaddrLength);
        return WSAEFAULT;
    }

    RtlZeroMemory(Sockaddr, *SockaddrLength);

    Sockaddr->sa_family = AF_INET;
    *((PUINT)Sockaddr->sa_data) = INADDR_BROADCAST;

    /* *SockaddrLength = Size; */

    return NO_ERROR;
}


INT
EXPORT
WSHGetProviderGuid(
    IN  LPWSTR ProviderName,
    OUT LPGUID ProviderGuid)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}


/*
Document from OSR how WSHGetSockaddrType works
http://www.osronline.com/ddkx/network/37wshfun_5lyq.htm
*/

INT
EXPORT
WSHGetSockaddrType(
    IN  PSOCKADDR Sockaddr,
    IN  DWORD SockaddrLength,
    OUT PSOCKADDR_INFO SockaddrInfo)
{
    PSOCKADDR_IN ipv4 = (PSOCKADDR_IN)Sockaddr;

    if (!ipv4 || !SockaddrInfo || SockaddrLength < sizeof(SOCKADDR_IN) ||
        ipv4->sin_family != AF_INET)
    {
        DPRINT1("Invalid parameter: %x %x %d %u\n", ipv4, SockaddrInfo, SockaddrLength, (ipv4 ? ipv4->sin_family : 0));
        return WSAEINVAL;
    }

    switch (ntohl(ipv4->sin_addr.s_addr))
    {
      case INADDR_ANY:
           SockaddrInfo->AddressInfo = SockaddrAddressInfoWildcard;
           break;

      case INADDR_BROADCAST:
           SockaddrInfo->AddressInfo = SockaddrAddressInfoBroadcast;
           break;

      case INADDR_LOOPBACK:
           SockaddrInfo->AddressInfo = SockaddrAddressInfoLoopback;
           break;

      default:
           SockaddrInfo->AddressInfo = SockaddrAddressInfoNormal;
	   break;
    }

    if (ntohs(ipv4->sin_port) == 0)
 	SockaddrInfo->EndpointInfo = SockaddrEndpointInfoWildcard;
    else if (ntohs(ipv4->sin_port) < IPPORT_RESERVED)
	SockaddrInfo->EndpointInfo = SockaddrEndpointInfoReserved;
    else
        SockaddrInfo->EndpointInfo = SockaddrEndpointInfoNormal;

    return NO_ERROR;
}

INT
EXPORT
WSHGetSocketInformation(
    IN  PVOID HelperDllSocketContext,
    IN  SOCKET SocketHandle,
    IN  HANDLE TdiAddressObjectHandle,
    IN  HANDLE TdiConnectionObjectHandle,
    IN  INT Level,
    IN  INT OptionName,
    OUT PCHAR OptionValue,
    OUT LPINT OptionLength)
{
    PSOCKET_CONTEXT Context = HelperDllSocketContext;

    if (!OptionLength)
        return WSAEFAULT;

    /* The socket's context, for a socket it accepts: without a buffer, how
     * large it is */
    if (Level == SOL_INTERNAL && OptionName == SO_CONTEXT)
    {
        if (OptionValue)
        {
            if (*OptionLength < (INT)sizeof(*Context))
                return WSAEFAULT;
            RtlCopyMemory(OptionValue, Context, sizeof(*Context));
        }
        *OptionLength = sizeof(*Context);
        return NO_ERROR;
    }

    if (!OptionValue)
        return WSAEFAULT;

    switch (Level)
    {
        case SOL_SOCKET:
            switch (OptionName)
            {
                case SO_DONTROUTE:
                    return WriteBooleanOption(Context->DontRoute, OptionValue, OptionLength);

                case SO_KEEPALIVE:
                    /* A connection's option: a socket of any other type
                     * than a stream socket has none */
                    if (Context->SocketType != SOCK_STREAM)
                        return WSAENOPROTOOPT;

                    return WriteBooleanOption(Context->KeepAlive, OptionValue, OptionLength);
            }
            break;

        case IPPROTO_IP:
            switch (OptionName)
            {
                case IP_UNICAST_IF:
                    if (*OptionLength < sizeof(DWORD))
                    {
                        *OptionLength = sizeof(DWORD);
                        return WSAEFAULT;
                    }

                    /* Returned exactly as it was set: network byte order */
                    *(DWORD*)OptionValue = Context->UnicastIf;
                    *OptionLength = sizeof(DWORD);
                    return NO_ERROR;

                /* What the helper last set them to on TCP/IP, which the
                 * socket's objects have; a new socket has those of a new
                 * address object */
                case IP_TTL:
                    return WriteIntOption(GetUlongOption(Context, OptionTtl, DEFAULT_TTL),
                                          OptionValue, OptionLength);

                case IP_DONTFRAGMENT:
                    /* A new stream socket's segments go out with DF set */
                    return WriteIntOption(GetUlongOption(Context, OptionDontFragment,
                                                         Context->SocketType == SOCK_STREAM),
                                          OptionValue, OptionLength);

                case IP_HDRINCL:
                    /* A raw socket's only */
                    if (Context->SocketType != SOCK_RAW)
                        return WSAEINVAL;

                    return WriteIntOption(GetUlongOption(Context, OptionHeaderInclude, FALSE),
                                          OptionValue, OptionLength);

                case IP_MULTICAST_TTL:
                    return WriteIntOption(GetUlongOption(Context, OptionMulticastTtl, DEFAULT_MULTICAST_TTL),
                                          OptionValue, OptionLength);

                case IP_MULTICAST_LOOP:
                    return WriteIntOption(GetUlongOption(Context, OptionMulticastLoop, TRUE),
                                          OptionValue, OptionLength);
            }
            break;

        case IPPROTO_TCP:
            /* A level of TCP sockets only: Windows (8.1) answers WSAEINVAL
             * on a socket of any other type */
            if (Context->SocketType != SOCK_STREAM)
                return WSAEINVAL;

            switch (OptionName)
            {
                case TCP_NODELAY:
                    /* A BOOLEAN, whatever length it was set with */
                    return WriteBooleanOption(Context->NoDelay, OptionValue, OptionLength);
            }
            break;

        case IPPROTO_UDP:
            break;

        default:
            /* Not a level of this helper */
            return WSAEINVAL;
    }

    /* Not an option of this helper */
    return WSAENOPROTOOPT;
}


INT
EXPORT
WSHGetWildcardSockaddr(
    IN  PVOID HelperDllSocketContext,
    OUT PSOCKADDR Sockaddr,
    OUT PINT SockaddrLength)
{
    INT Size = 2 * sizeof(UINT);

    if (*SockaddrLength < Size)
    {
        DPRINT1("Socket address length too small: %d\n", *SockaddrLength);
        return WSAEFAULT;
    }

    RtlZeroMemory(Sockaddr, *SockaddrLength);

    Sockaddr->sa_family = AF_INET;
    *((PUINT)Sockaddr->sa_data) = INADDR_ANY;

    /* *SockaddrLength = Size; */

    return NO_ERROR;
}


DWORD
EXPORT
WSHGetWinsockMapping(
    OUT PWINSOCK_MAPPING Mapping,
    IN  DWORD MappingLength)
{
    DWORD Rows = 6;
    DWORD Columns = 3;
    DWORD Size = 2 * sizeof(DWORD) + Columns * Rows * sizeof(DWORD);

    if (MappingLength < Size)
    {
        DPRINT1("Mapping length too small: %d\n", MappingLength);
        return Size;
    }

    Mapping->Rows = Rows;
    Mapping->Columns = Columns;

    Mapping->Mapping[0].AddressFamily = AF_INET;
    Mapping->Mapping[0].SocketType = SOCK_STREAM;
    Mapping->Mapping[0].Protocol = 0;

    Mapping->Mapping[1].AddressFamily = AF_INET;
    Mapping->Mapping[1].SocketType = SOCK_STREAM;
    Mapping->Mapping[1].Protocol = IPPROTO_TCP;

    Mapping->Mapping[2].AddressFamily = AF_INET;
    Mapping->Mapping[2].SocketType = SOCK_DGRAM;
    Mapping->Mapping[2].Protocol = 0;

    Mapping->Mapping[3].AddressFamily = AF_INET;
    Mapping->Mapping[3].SocketType = SOCK_DGRAM;
    Mapping->Mapping[3].Protocol = IPPROTO_UDP;

    Mapping->Mapping[4].AddressFamily = AF_INET;
    Mapping->Mapping[4].SocketType = SOCK_RAW;
    Mapping->Mapping[4].Protocol = 0;

    Mapping->Mapping[5].AddressFamily = AF_INET;
    Mapping->Mapping[5].SocketType = SOCK_RAW;
    Mapping->Mapping[5].Protocol = IPPROTO_ICMP;

    return NO_ERROR;
}


INT
EXPORT
WSHGetWSAProtocolInfo(
    IN  LPWSTR ProviderName,
    OUT LPWSAPROTOCOL_INFOW *ProtocolInfo,
    OUT LPDWORD ProtocolInfoEntries)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}


INT
EXPORT
WSHIoctl(
    IN  PVOID HelperDllSocketContext,
    IN  SOCKET SocketHandle,
    IN  HANDLE TdiAddressObjectHandle,
    IN  HANDLE TdiConnectionObjectHandle,
    IN  DWORD IoControlCode,
    IN  LPVOID InputBuffer,
    IN  DWORD InputBufferLength,
    IN  LPVOID OutputBuffer,
    IN  DWORD OutputBufferLength,
    OUT LPDWORD NumberOfBytesReturned,
    IN  LPWSAOVERLAPPED Overlapped,
    IN  LPWSAOVERLAPPED_COMPLETION_ROUTINE CompletionRoutine,
    OUT LPBOOL NeedsCompletion)
{
    INT res;
    PSOCKET_CONTEXT Context = HelperDllSocketContext;

    /* All of this is done at once, an overlapped request is left to the caller */
    if (NeedsCompletion)
        *NeedsCompletion = TRUE;

    if (IoControlCode == SIO_GET_INTERFACE_LIST)
    {
        res = WSHIoctl_GetInterfaceList(
            OutputBuffer,
            OutputBufferLength,
            NumberOfBytesReturned,
            NeedsCompletion);
        return res;
    }
    else if (IoControlCode == SIO_KEEPALIVE_VALS)
    {
        if (!InputBuffer || InputBufferLength != sizeof(struct tcp_keepalive))
        {
            return WSAEINVAL;
        }

        /* A TCP connection's: a raw socket of protocol IPPROTO_TCP gets no
         * connection to set them on either.  Windows (8.1) answers
         * WSAEOPNOTSUPP, where SO_KEEPALIVE answers WSAENOPROTOOPT. */
        if (Context->SocketType != SOCK_STREAM)
            return WSAEOPNOTSUPP;

        /* Track the on/off state so WSHGetSocketInformation can report it */
        Context->KeepAlive = (((struct tcp_keepalive*)InputBuffer)->onoff != 0);

        return SetOption(Context, OptionKeepAliveValues, InputBuffer, InputBufferLength,
                         TdiAddressObjectHandle, TdiConnectionObjectHandle);
    }

    return WSAEINVAL;
}


INT
EXPORT
WSHJoinLeaf(
    IN  PVOID HelperDllSocketContext,
    IN  SOCKET SocketHandle,
    IN  HANDLE TdiAddressObjectHandle,
    IN  HANDLE TdiConnectionObjectHandle,
    IN  PVOID LeafHelperDllSocketContext,
    IN  SOCKET LeafSocketHandle,
    IN  PSOCKADDR Sockaddr,
    IN  DWORD SockaddrLength,
    IN  LPWSABUF CallerData,
    IN  LPWSABUF CalleeData,
    IN  LPQOS SocketQOS,
    IN  LPQOS GroupQOS,
    IN  DWORD Flags)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}

/* The handle a request of the kind Type goes on: a request for a connection
 * goes on the socket's TDI connection object.  So does one for the address
 * object of a socket that has a connection: the connection sends with its
 * own address object options, which it starts with those of its address
 * object (an accepted socket's is the listener's) and keeps for itself.  A
 * socket without a connection has them on its address object.  Either
 * handle is NULL until the socket has that object. */
static
HANDLE
GetRequestHandle(
    _In_ ULONG Type,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle)
{
    if (Type == INFO_TYPE_CONNECTION || TdiConnectionObjectHandle)
        return TdiConnectionObjectHandle;

    return TdiAddressObjectHandle;
}

/* Sets an option of the socket's TDI object Handle: the object the request is
 * sent on is the one it is for, the entity it names only says the kind */
INT
SendRequest(
    _In_ HANDLE Handle,
    _In_ PTCP_REQUEST_SET_INFORMATION_EX Info)
{
    BOOL Success;
    DWORD BytesReturned;

    Success = DeviceIoControl(Handle,
                              IOCTL_TCP_SET_INFORMATION_EX,
                              Info,
                              FIELD_OFFSET(TCP_REQUEST_SET_INFORMATION_EX, Buffer) + Info->BufferSize,
                              NULL,
                              0,
                              &BytesReturned,
                              NULL);

    DPRINT("DeviceIoControl: %ld\n", (Success ? NO_ERROR : GetLastError()));

    if (!Success)
        return WSAEINVAL;

    return NO_ERROR;
}

/* A request to set option Id of the kind Type to the Length bytes of Value */
static
PTCP_REQUEST_SET_INFORMATION_EX
AllocateRequest(
    _In_ PSOCKET_CONTEXT Context,
    _In_ ULONG Type,
    _In_ ULONG Id,
    _In_reads_bytes_(Length) const VOID *Value,
    _In_ ULONG Length)
{
    PTCP_REQUEST_SET_INFORMATION_EX Info;

    Info = HeapAlloc(GetProcessHeap(), 0, FIELD_OFFSET(TCP_REQUEST_SET_INFORMATION_EX, Buffer) + Length);
    if (!Info)
        return NULL;

    Info->ID.toi_entity.tei_entity = (Context->SocketType == SOCK_STREAM) ? CO_TL_ENTITY : CL_TL_ENTITY;
    Info->ID.toi_entity.tei_instance = 0;
    Info->ID.toi_class = INFO_CLASS_PROTOCOL;
    Info->ID.toi_type = Type;
    Info->ID.toi_id = Id;
    Info->BufferSize = Length;
    memcpy(Info->Buffer, Value, Length);

    return Info;
}

/* Keeps Info, which it frees if it cannot, until the socket has the object
 * it is for */
static
INT
QueueRequest(
    _In_ PSOCKET_CONTEXT Context,
    _In_ PTCP_REQUEST_SET_INFORMATION_EX Info)
{
    PQUEUED_REQUEST Queued, *Link;

    Queued = HeapAlloc(GetProcessHeap(), 0, sizeof(*Queued));
    if (!Queued)
    {
        HeapFree(GetProcessHeap(), 0, Info);
        return WSAENOBUFS;
    }
    Queued->Info = Info;
    Queued->Next = NULL;

    /* In the order they were set */
    for (Link = &Context->RequestQueue; *Link; Link = &(*Link)->Next)
        ;
    *Link = Queued;

    return NO_ERROR;
}

/* Sends Info, which it frees, or keeps it until the socket has the object
 * it is for: an option set before bind, connect or accept is set then */
static
INT
SendOrQueueRequest(
    _In_ PSOCKET_CONTEXT Context,
    _In_ PTCP_REQUEST_SET_INFORMATION_EX Info,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle)
{
    HANDLE Handle;
    INT Status;

    Handle = GetRequestHandle(Info->ID.toi_type, TdiAddressObjectHandle, TdiConnectionObjectHandle);
    if (Handle)
    {
        Status = SendRequest(Handle, Info);
        HeapFree(GetProcessHeap(), 0, Info);
        return Status;
    }

    return QueueRequest(Context, Info);
}

/* Sends the kept requests for the objects the socket now has */
static
VOID
SendQueuedRequests(
    _In_ PSOCKET_CONTEXT Context,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle)
{
    PQUEUED_REQUEST Queued, *Link;
    HANDLE Handle;

    Link = &Context->RequestQueue;
    while ((Queued = *Link))
    {
        Handle = GetRequestHandle(Queued->Info->ID.toi_type, TdiAddressObjectHandle, TdiConnectionObjectHandle);
        if (!Handle)
        {
            Link = &Queued->Next;
            continue;
        }

        SendRequest(Handle, Queued->Info);

        *Link = Queued->Next;
        HeapFree(GetProcessHeap(), 0, Queued->Info);
        HeapFree(GetProcessHeap(), 0, Queued);
    }
}

/* Sets the option of Slot to the Length bytes of Value, now or once the
 * socket has the object it is for, and remembers it for the sockets this
 * one accepts */
static
INT
SetOption(
    _In_ PSOCKET_CONTEXT Context,
    _In_ SOCKET_OPTION_SLOT Slot,
    _In_reads_bytes_(Length) const VOID *Value,
    _In_ ULONG Length,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle)
{
    PTCP_REQUEST_SET_INFORMATION_EX Info;
    PSOCKET_OPTION Option = &Context->Options[Slot];
    ULONG Kept;
    INT Status;

    Info = AllocateRequest(Context, OptionIds[Slot].Type, OptionIds[Slot].Id, Value, Length);
    if (!Info)
        return WSAENOBUFS;

    /* TCP/IP reads no option past its first sizeof(Option->Value) bytes */
    Kept = min(Length, sizeof(Option->Value));

    Status = SendOrQueueRequest(Context, Info, TdiAddressObjectHandle, TdiConnectionObjectHandle);
    if (Status == NO_ERROR)
    {
        RtlCopyMemory(Option->Value, Value, Kept);
        Option->Length = Kept;
    }

    return Status;
}

/* A socket the listening socket whose context Parent is a copy of accepted
 * has the options that one has.  Context is the accepted socket's. */
static
INT
InheritOptions(
    _In_ PSOCKET_CONTEXT Context,
    _In_reads_bytes_(ParentLength) const SOCKET_CONTEXT *Parent,
    _In_ INT ParentLength,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle)
{
    ULONG Slot;

    if (!Context || !Parent || ParentLength < (INT)sizeof(*Parent))
        return WSAEINVAL;

    Context->DontRoute = Parent->DontRoute;
    Context->KeepAlive = Parent->KeepAlive;
    Context->NoDelay = Parent->NoDelay;
    Context->UnicastIf = Parent->UnicastIf;

    /* Set on this socket's own objects, as the listening socket set them
     * (an option that does not take on them now is not one it has) */
    for (Slot = 0; Slot < OptionSlotCount; Slot++)
    {
        if (!Parent->Options[Slot].Length)
            continue;

        SetOption(Context,
                  (SOCKET_OPTION_SLOT)Slot,
                  Parent->Options[Slot].Value,
                  Parent->Options[Slot].Length,
                  TdiAddressObjectHandle,
                  TdiConnectionObjectHandle);
    }

    return NO_ERROR;
}

/* A socket WSADuplicateSocket() made is the socket whose context Original
 * is a copy of: its context is a copy too, made here.  Its TDI objects are
 * that socket's: the options the original set on the ones it had are on
 * them, and those it kept for the ones it did not have yet are set once the
 * duplicate has them. */
static
INT
ImportContext(
    _In_reads_bytes_(OriginalLength) const SOCKET_CONTEXT *Original,
    _In_ INT OriginalLength,
    _In_opt_ HANDLE TdiAddressObjectHandle,
    _In_opt_ HANDLE TdiConnectionObjectHandle,
    _Out_ PSOCKET_CONTEXT *NewContext)
{
    PSOCKET_CONTEXT Context;
    PTCP_REQUEST_SET_INFORMATION_EX Info;
    ULONG Slot;
    INT Status;

    if (!Original || OriginalLength < (INT)sizeof(*Original))
        return WSAEINVAL;

    Context = HeapAlloc(GetProcessHeap(), 0, sizeof(*Context));
    if (!Context)
        return WSAENOBUFS;
    RtlCopyMemory(Context, Original, sizeof(*Context));
    Context->RequestQueue = NULL;

    for (Slot = 0; Slot < OptionSlotCount; Slot++)
    {
        if (!Context->Options[Slot].Length ||
            GetRequestHandle(OptionIds[Slot].Type, TdiAddressObjectHandle, TdiConnectionObjectHandle))
        {
            continue;
        }

        Info = AllocateRequest(Context,
                               OptionIds[Slot].Type,
                               OptionIds[Slot].Id,
                               Context->Options[Slot].Value,
                               Context->Options[Slot].Length);
        Status = Info ? QueueRequest(Context, Info) : WSAENOBUFS;
        if (Status != NO_ERROR)
        {
            WSHNotify(Context, INVALID_SOCKET, NULL, NULL, WSH_NOTIFY_CLOSE);
            return Status;
        }
    }

    *NewContext = Context;
    return NO_ERROR;
}

INT
EXPORT
WSHNotify(
    IN  PVOID HelperDllSocketContext,
    IN  SOCKET SocketHandle,
    IN  HANDLE TdiAddressObjectHandle,
    IN  HANDLE TdiConnectionObjectHandle,
    IN  DWORD NotifyEvent)
{
    PSOCKET_CONTEXT Context = HelperDllSocketContext;
    PQUEUED_REQUEST QueuedRequest, NextQueuedRequest;

    switch (NotifyEvent)
    {
        case WSH_NOTIFY_CLOSE:
            DPRINT("WSHNotify: WSH_NOTIFY_CLOSE\n");
            QueuedRequest = Context->RequestQueue;
            while (QueuedRequest)
            {
                NextQueuedRequest = QueuedRequest->Next;

                HeapFree(GetProcessHeap(), 0, QueuedRequest->Info);
                HeapFree(GetProcessHeap(), 0, QueuedRequest);

                QueuedRequest = NextQueuedRequest;
            }
            HeapFree(GetProcessHeap(), 0, HelperDllSocketContext);
            break;


        case WSH_NOTIFY_BIND:
            DPRINT("WSHNotify: WSH_NOTIFY_BIND\n");
            /* The options of the address object go on the handle of the
             * socket's own address object, which it now has */
            Context->SocketState = SocketStateBound;
            SendQueuedRequests(Context, TdiAddressObjectHandle, TdiConnectionObjectHandle);
            break;

        case WSH_NOTIFY_LISTEN:
            DPRINT("WSHNotify: WSH_NOTIFY_LISTEN\n");
            Context->SocketState = SocketStateListening;
            break;

        case WSH_NOTIFY_CONNECT:
        case WSH_NOTIFY_ACCEPT:
            DPRINT("WSHNotify: %s\n",
                   NotifyEvent == WSH_NOTIFY_CONNECT ? "WSH_NOTIFY_CONNECT" : "WSH_NOTIFY_ACCEPT");
            /* The options of the connection go on the handle of the
             * socket's own connection, which it now has */
            Context->SocketState = SocketStateConnected;
            SendQueuedRequests(Context, TdiAddressObjectHandle, TdiConnectionObjectHandle);
            break;

        case WSH_NOTIFY_CONNECT_ERROR:
            DPRINT("WSHNotify: WSH_NOTIFY_CONNECT_ERROR\n");
            if (Context->SocketState == SocketStateConnected)
                Context->SocketState = SocketStateBound;
            break;

        case WSH_NOTIFY_SHUTDOWN_RECEIVE:
        case WSH_NOTIFY_SHUTDOWN_SEND:
        case WSH_NOTIFY_SHUTDOWN_ALL:
            DPRINT("WSHNotify: shutdown event %lu\n", NotifyEvent);
            break;

        default:
            DPRINT1("Unwanted notification received! (%ld)\n", NotifyEvent);
            break;
    }

    return NO_ERROR;
}


INT
EXPORT
WSHOpenSocket(
    IN OUT  PINT AddressFamily,
    IN OUT  PINT SocketType,
    IN OUT  PINT Protocol,
    OUT     PUNICODE_STRING TransportDeviceName,
    OUT     PVOID HelperDllSocketContext,
    OUT     PDWORD NotificationEvents)
/*
 * FUNCTION: Opens a socket
 */
{
    return WSHOpenSocket2(AddressFamily,
                          SocketType,
                          Protocol,
                          0,
                          0,
                          TransportDeviceName,
                          HelperDllSocketContext,
                          NotificationEvents);
}


INT
EXPORT
WSHOpenSocket2(
    OUT PINT AddressFamily,
    IN  OUT PINT SocketType,
    IN  OUT PINT Protocol,
    IN  GROUP Group,
    IN  DWORD Flags,
    OUT PUNICODE_STRING TransportDeviceName,
    OUT PVOID *HelperDllSocketContext,
    OUT PDWORD NotificationEvents)
/*
 * FUNCTION: Opens a socket
 * ARGUMENTS:
 *     AddressFamily          = Address of buffer with address family (updated)
 *     SocketType             = Address of buffer with type of socket (updated)
 *     Protocol               = Address of buffer with protocol number (updated)
 *     Group                  = Socket group
 *     Flags                  = Socket flags
 *     TransportDeviceName    = Address of buffer to place name of transport device
 *     HelperDllSocketContext = Address of buffer to place socket context pointer
 *     NotificationEvents     = Address of buffer to place flags for event notification
 * RETURNS:
 *     Status of operation
 * NOTES:
 *     Mapping tripple is returned in an canonicalized form
 */
{
    PSOCKET_CONTEXT Context;
    UNICODE_STRING String;
    UNICODE_STRING TcpDeviceName = RTL_CONSTANT_STRING(DD_TCP_DEVICE_NAME);
    UNICODE_STRING UdpDeviceName = RTL_CONSTANT_STRING(DD_UDP_DEVICE_NAME);
    UNICODE_STRING RawDeviceName = RTL_CONSTANT_STRING(DD_RAW_IP_DEVICE_NAME);

    DPRINT("WSHOpenSocket2 called\n");

    switch (*SocketType) {
    case SOCK_STREAM:
        String = TcpDeviceName;
        break;

    case SOCK_DGRAM:
        String = UdpDeviceName;
        break;

    case SOCK_RAW:
        if ((*Protocol < 0) || (*Protocol > 255))
          return WSAEINVAL;

        String = RawDeviceName;
        break;

    default:
        return WSAEINVAL;
    }

    RtlInitUnicodeString(TransportDeviceName, NULL);

    TransportDeviceName->MaximumLength = String.Length +        /* Transport device name */
                                         (4 * sizeof(WCHAR) +   /* Separator and protocol */
                                         sizeof(UNICODE_NULL)); /* Terminating null */

    TransportDeviceName->Buffer = HeapAlloc(
        GetProcessHeap(),
        0,
        TransportDeviceName->MaximumLength);

    if (!TransportDeviceName->Buffer)
        return WSAENOBUFS;

    /* Append the transport device name */
    RtlAppendUnicodeStringToString(TransportDeviceName, &String);

    if (*SocketType == SOCK_RAW) {
        /* Append a separator */
        TransportDeviceName->Buffer[TransportDeviceName->Length / sizeof(WCHAR)] = OBJ_NAME_PATH_SEPARATOR;
        TransportDeviceName->Length += sizeof(WCHAR);
        TransportDeviceName->Buffer[TransportDeviceName->Length / sizeof(WCHAR)] = UNICODE_NULL;

        /* Append the protocol number */
        String.Buffer = TransportDeviceName->Buffer + (TransportDeviceName->Length / sizeof(WCHAR));
        String.Length = 0;
        String.MaximumLength = TransportDeviceName->MaximumLength - TransportDeviceName->Length;

        RtlIntegerToUnicodeString((ULONG)*Protocol, 10, &String);

        TransportDeviceName->Length += String.Length;
    }

    /* Setup a socket context area */

    Context = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(SOCKET_CONTEXT));
    if (!Context) {
        RtlFreeUnicodeString(TransportDeviceName);
        return WSAENOBUFS;
    }

    Context->AddressFamily = *AddressFamily;
    Context->SocketType    = *SocketType;
    Context->Protocol      = *Protocol;
    Context->Flags         = Flags;
    Context->SocketState   = SocketStateCreated;

    *HelperDllSocketContext = Context;
    *NotificationEvents = WSH_NOTIFY_CLOSE |
                          WSH_NOTIFY_BIND |
                          WSH_NOTIFY_LISTEN |
                          WSH_NOTIFY_CONNECT |
                          WSH_NOTIFY_ACCEPT |
                          WSH_NOTIFY_CONNECT_ERROR |
                          WSH_NOTIFY_SHUTDOWN_RECEIVE |
                          WSH_NOTIFY_SHUTDOWN_SEND |
                          WSH_NOTIFY_SHUTDOWN_ALL;

    return NO_ERROR;
}

INT
EXPORT
WSHSetSocketInformation(
    IN  PVOID HelperDllSocketContext,
    IN  SOCKET SocketHandle,
    IN  HANDLE TdiAddressObjectHandle,
    IN  HANDLE TdiConnectionObjectHandle,
    IN  INT Level,
    IN  INT OptionName,
    IN  PCHAR OptionValue,
    IN  INT OptionLength)
{
    PSOCKET_CONTEXT Context = HelperDllSocketContext;
    SOCKET_OPTION_SLOT Slot;
    ULONG IfIndex, Value;
    BOOLEAN NoDelay;
    INT Status;

    DPRINT("WSHSetSocketInformation\n");

    if (Level == SOL_INTERNAL && OptionName == SO_CONTEXT)
    {
        /* A socket WSADuplicateSocket() made, which has no context yet:
         * OptionValue is the context of the socket it is, and takes back a
         * pointer to the duplicate's own */
        if (!Context)
        {
            Status = ImportContext((const SOCKET_CONTEXT *)OptionValue,
                                   OptionLength,
                                   TdiAddressObjectHandle,
                                   TdiConnectionObjectHandle,
                                   &Context);
            if (Status == NO_ERROR)
                *(PSOCKET_CONTEXT UNALIGNED *)OptionValue = Context;
            return Status;
        }

        /* A socket the listening socket accepted: OptionValue is the
         * listening socket's context, whose options it has too */
        return InheritOptions(Context,
                              (const SOCKET_CONTEXT *)OptionValue,
                              OptionLength,
                              TdiAddressObjectHandle,
                              TdiConnectionObjectHandle);
    }

    switch (Level)
    {
        case SOL_SOCKET:
            switch (OptionName)
            {
                /* BOOLEANs: the first byte of any length but 0 (Wine's
                 * test_optsize() on Windows) */
                case SO_DONTROUTE:
                    if (OptionLength < (INT)sizeof(BOOLEAN))
                    {
                        return WSAEFAULT;
                    }
                    Context->DontRoute = (*OptionValue != 0);
                    /* This is silently ignored on Windows */
                    return 0;

                case SO_KEEPALIVE:
                    /* A connection's option: a socket of any other type
                     * gets no connection to set it on */
                    if (Context->SocketType != SOCK_STREAM)
                    {
                        return WSAENOPROTOOPT;
                    }
                    if (OptionLength < (INT)sizeof(BOOLEAN))
                    {
                        return WSAEFAULT;
                    }
                    /* TCP/IP takes TCP_SOCKET_KEEPALIVE as a DWORD */
                    Value = (*OptionValue != 0);
                    Status = SetOption(Context, OptionKeepAlive, &Value, sizeof(Value),
                                       TdiAddressObjectHandle, TdiConnectionObjectHandle);
                    /* Remember it for WSHGetSocketInformation */
                    if (Status == NO_ERROR)
                        Context->KeepAlive = (BOOLEAN)Value;
                    return Status;

                default:
                    /* Invalid option */
                    DPRINT1("Set: Received unexpected SOL_SOCKET option %d\n", OptionName);
                    return WSAENOPROTOOPT;
            }
            break;

        case IPPROTO_IP:
            switch (OptionName)
            {
                /* Send these to TCPIP, which takes them as a ULONG */
                case IP_TTL:
                case IP_MULTICAST_TTL:
                    if (OptionLength < (INT)sizeof(UCHAR))
                    {
                        return WSAEFAULT;
                    }
                    /* A time to live is a byte */
                    Value = ReadIntOption(OptionValue, OptionLength);
                    if (Value > MAXUCHAR)
                    {
                        return WSAEINVAL;
                    }
                    Slot = (OptionName == IP_TTL) ? OptionTtl : OptionMulticastTtl;
                    break;

                case IP_MULTICAST_LOOP:
                    if (OptionLength < (INT)sizeof(UCHAR))
                    {
                        return WSAEFAULT;
                    }
                    Value = (ReadIntOption(OptionValue, OptionLength) != 0);
                    Slot = OptionMulticastLoop;
                    break;

                case IP_HDRINCL:
                    /* A raw socket's only */
                    if (Context->SocketType != SOCK_RAW)
                    {
                        return WSAEINVAL;
                    }
                    /* Fall through */
                case IP_DONTFRAGMENT:
                    if (OptionLength < (INT)sizeof(UCHAR))
                    {
                        return WSAEFAULT;
                    }
                    Value = (ReadIntOption(OptionValue, OptionLength) != 0);
                    Slot = (OptionName == IP_HDRINCL) ? OptionHeaderInclude : OptionDontFragment;
                    break;

                case IP_UNICAST_IF:
                    if (OptionLength < sizeof(DWORD))
                    {
                        return WSAEFAULT;
                    }
                    /* Windows takes the interface index in network byte
                     * order here.  TCPIP stores and compares it in host byte
                     * order */
                    IfIndex = RtlUlongByteSwap(*(PULONG)OptionValue);
                    Status = SetOption(Context, OptionUnicastIf, &IfIndex, sizeof(IfIndex),
                                       TdiAddressObjectHandle, TdiConnectionObjectHandle);
                    /* Remember it for WSHGetSocketInformation */
                    if (Status == NO_ERROR)
                        Context->UnicastIf = *(DWORD*)OptionValue;
                    return Status;

                /* Options of Windows that are not implemented */
                case IP_OPTIONS:
                case IP_TOS:
                case IP_MULTICAST_IF:
                case IP_ADD_MEMBERSHIP:
                case IP_DROP_MEMBERSHIP:
                case IP_ADD_SOURCE_MEMBERSHIP:
                case IP_DROP_SOURCE_MEMBERSHIP:
                case IP_BLOCK_SOURCE:
                case IP_UNBLOCK_SOURCE:
                case IP_PKTINFO:
                case IP_HOPLIMIT:
                case IP_RECEIVE_BROADCAST:
                case IP_RECVIF:
                case IP_RECVDSTADDR:
                case IP_IFLIST:
                case IP_ADD_IFLIST:
                case IP_DEL_IFLIST:
                case IP_RTHDR:
                case IP_RECVRTHDR:
                case IP_TCLASS:
                case IP_RECVTCLASS:
                case IP_ORIGINAL_ARRIVAL_IF:
                    DPRINT1("Set: Unimplemented IPPROTO_IP option %d\n", OptionName);
                    return NO_ERROR;

                default:
                    /* Not an option of this level */
                    DPRINT1("Set: Received unknown IPPROTO_IP option %d\n", OptionName);
                    return WSAENOPROTOOPT;
            }
            break;

        case IPPROTO_TCP:
            /* A level of TCP sockets only: a socket of any other type gets
             * no connection to set it on, and Windows (8.1) answers
             * WSAEINVAL */
            if (Context->SocketType != SOCK_STREAM)
            {
                return WSAEINVAL;
            }

            switch (OptionName)
            {
                case TCP_NODELAY:
                    /* Any length: the option is its first byte */
                    if (OptionLength < (INT)sizeof(CHAR))
                    {
                        return WSAEFAULT;
                    }
                    NoDelay = (*OptionValue != 0);
                    Status = SetOption(Context, OptionNoDelay, &NoDelay, sizeof(NoDelay),
                                       TdiAddressObjectHandle, TdiConnectionObjectHandle);
                    /* Remember it for WSHGetSocketInformation */
                    if (Status == NO_ERROR)
                        Context->NoDelay = NoDelay;
                    return Status;

                /* Options of Windows that are not implemented */
                case TCP_EXPEDITED_1122:
                case TCP_KEEPALIVE:
                case TCP_MAXSEG:
                case TCP_MAXRT:
                case TCP_STDURG:
                case TCP_NOURG:
                case TCP_ATMARK:
                case TCP_NOSYNRETRIES:
                case TCP_TIMESTAMPS:
                case TCP_OFFLOAD_PREFERENCE:
                case TCP_CONGESTION_ALGORITHM:
                case TCP_DELAY_FIN_ACK:
                case TCP_MAXRTMS:
                case TCP_FASTOPEN:
                case TCP_KEEPCNT:
                case TCP_KEEPINTVL:
                case TCP_FAIL_CONNECT_ON_ICMP_ERROR:
                case TCP_ICMP_ERROR_INFO:
                case TCP_BSDURGENT:
                    DPRINT1("Set: Unimplemented IPPROTO_TCP option %d\n", OptionName);
                    return NO_ERROR;

                default:
                    /* Not an option of this level */
                    DPRINT1("Set: Received unknown IPPROTO_TCP option %d\n", OptionName);
                    return WSAENOPROTOOPT;
            }
            break;

        case IPPROTO_UDP:
            switch (OptionName)
            {
                /* Options of Windows that are not implemented */
                case UDP_NOCHECKSUM:
                case UDP_CHECKSUM_COVERAGE:
                    DPRINT1("Set: Unimplemented IPPROTO_UDP option %d\n", OptionName);
                    return NO_ERROR;

                default:
                    /* Not an option of this level: unlike the other levels,
                     * Windows (8.1) answers WSAEINVAL */
                    DPRINT1("Set: Received unknown IPPROTO_UDP option %d\n", OptionName);
                    return WSAEINVAL;
            }
            break;

        default:
            /* Not a level of this helper */
            DPRINT1("Set: Received unknown level %d, option %d\n", Level, OptionName);
            return WSAEINVAL;
    }

    return SetOption(Context, Slot, &Value, sizeof(Value),
                     TdiAddressObjectHandle, TdiConnectionObjectHandle);
}


INT
EXPORT
WSHStringToAddress(
    IN      LPWSTR AddressString,
    IN      DWORD AddressFamily,
    IN      LPWSAPROTOCOL_INFOW ProtocolInfo    OPTIONAL,
    OUT     LPSOCKADDR Address,
    IN OUT  LPDWORD AddressStringLength)
{
    UNIMPLEMENTED;

    return NO_ERROR;
}

/* EOF */
