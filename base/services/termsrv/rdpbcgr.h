/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Minimal MS-RDPBCGR connection sequence byte helpers
 */

#pragma once

#include <windef.h>

typedef enum _TERMSRV_RDPBCGR_RESULT
{
    TermSrvRdpBcgrSuccess = 0,
    TermSrvRdpBcgrNeedMoreData,
    TermSrvRdpBcgrBufferTooSmall,
    TermSrvRdpBcgrInvalidHeader,
    TermSrvRdpBcgrInvalidLength,
    TermSrvRdpBcgrUnsupportedPdu
} TERMSRV_RDPBCGR_RESULT;

typedef enum _TERMSRV_RDPBCGR_NEG_TYPE
{
    TermSrvRdpBcgrNegRequest = 0x01,
    TermSrvRdpBcgrNegResponse = 0x02,
    TermSrvRdpBcgrNegFailure = 0x03
} TERMSRV_RDPBCGR_NEG_TYPE;

typedef enum _TERMSRV_RDPBCGR_PROTOCOL
{
    TermSrvRdpBcgrProtocolStandard = 0x00000000,
    TermSrvRdpBcgrProtocolSsl = 0x00000001,
    TermSrvRdpBcgrProtocolCredSsp = 0x00000002,
    TermSrvRdpBcgrProtocolHybridEx = 0x00000008,
    TermSrvRdpBcgrProtocolRdstls = 0x00000010
} TERMSRV_RDPBCGR_PROTOCOL;

typedef struct _TERMSRV_RDPBCGR_NEGOTIATION
{
    UCHAR Type;
    UCHAR Flags;
    USHORT Length;
    ULONG Protocols;
} TERMSRV_RDPBCGR_NEGOTIATION;

typedef struct _TERMSRV_RDPBCGR_CONNECTION_REQUEST
{
    USHORT DestinationReference;
    USHORT SourceReference;
    UCHAR ClassOption;
    const UCHAR *Cookie;
    USHORT CookieLength;
    BOOL HasCookie;
    BOOL HasNegotiation;
    TERMSRV_RDPBCGR_NEGOTIATION Negotiation;
} TERMSRV_RDPBCGR_CONNECTION_REQUEST;

typedef struct _TERMSRV_RDPBCGR_CONNECTION_CONFIRM
{
    USHORT DestinationReference;
    USHORT SourceReference;
    UCHAR ClassOption;
    BOOL HasNegotiation;
    TERMSRV_RDPBCGR_NEGOTIATION Negotiation;
} TERMSRV_RDPBCGR_CONNECTION_CONFIRM;

typedef struct _TERMSRV_RDPBCGR_MCS_CONNECT_INITIAL
{
    const UCHAR *Payload;
    SIZE_T PayloadLength;
} TERMSRV_RDPBCGR_MCS_CONNECT_INITIAL;

typedef struct _TERMSRV_RDPBCGR_MCS_ATTACH_USER_CONFIRM
{
    USHORT UserChannelId;
} TERMSRV_RDPBCGR_MCS_ATTACH_USER_CONFIRM;

typedef struct _TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_REQUEST
{
    USHORT Initiator;
    USHORT ChannelId;
} TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_REQUEST;

typedef struct _TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_CONFIRM
{
    USHORT Initiator;
    USHORT RequestedChannelId;
    USHORT ConfirmedChannelId;
} TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_CONFIRM;

typedef struct _TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD
{
    USHORT Initiator;
    USHORT ChannelId;
    UCHAR Priority;
    const UCHAR *Payload;
    SIZE_T PayloadLength;
} TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD;

typedef struct _TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD
{
    USHORT Initiator;
    USHORT ChannelId;
    UCHAR Priority;
    ULONG Flags;
    const UCHAR *Payload;
    SIZE_T PayloadLength;
} TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD;

/* TS_INFO_PACKET (MS-RDPBCGR 2.2.1.11.1.1): the part of the Client Info PDU
 * that carries the logon credentials. Strings are NUL-terminated copies. */
#define TERMSRV_RDPBCGR_INFO_AUTOLOGON 0x00000008
#define TERMSRV_RDPBCGR_INFO_UNICODE 0x00000010
#define TERMSRV_RDPBCGR_INFO_MAX_FIELD_BYTES 512
#define TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS (TERMSRV_RDPBCGR_INFO_MAX_FIELD_BYTES / 2 + 1)

typedef struct _TERMSRV_RDPBCGR_INFO_PACKET
{
    ULONG CodePage;
    ULONG Flags;
    WCHAR Domain[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
    WCHAR UserName[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
    WCHAR Password[TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS];
} TERMSRV_RDPBCGR_INFO_PACKET;

#define TERMSRV_RDPBCGR_MAX_INPUT_EVENTS 255

/* One input event as it came off the wire. EventType is the slow-path
 * messageType (INPUT_EVENT_SCANCODE 0x0004, INPUT_EVENT_MOUSE 0x8001, ...) for
 * slow-path PDUs and the fast-path eventCode (0 scancode, 1 mouse, ...) for
 * fast-path PDUs; Flags are that path's own flags for the event. */
typedef struct _TERMSRV_RDPBCGR_INPUT_EVENT
{
    USHORT EventType;
    USHORT Flags;
    USHORT KeyCode;
    USHORT PointerX;
    USHORT PointerY;
} TERMSRV_RDPBCGR_INPUT_EVENT;

typedef struct _TERMSRV_RDPBCGR_INPUT_EVENTS
{
    USHORT NumberEvents;
    TERMSRV_RDPBCGR_INPUT_EVENT Events[TERMSRV_RDPBCGR_MAX_INPUT_EVENTS];
    ULONG FirstEventTime;
    USHORT FirstMessageType;
    USHORT FirstDeviceFlags;
    USHORT FirstKeyboardCode;
    USHORT FirstPointerX;
    USHORT FirstPointerY;
} TERMSRV_RDPBCGR_INPUT_EVENTS;

typedef struct _TERMSRV_RDPBCGR_FASTPATH_INPUT_EVENTS
{
    USHORT NumberEvents;
    TERMSRV_RDPBCGR_INPUT_EVENT Events[TERMSRV_RDPBCGR_MAX_INPUT_EVENTS];
    UCHAR FirstEventCode;
    USHORT FirstEventFlags;
    USHORT FirstKeyboardCode;
    USHORT FirstPointerX;
    USHORT FirstPointerY;
} TERMSRV_RDPBCGR_FASTPATH_INPUT_EVENTS;

typedef struct _TERMSRV_RDPBCGR_SHARE_DATA_PDU
{
    USHORT Initiator;
    USHORT ChannelId;
    UCHAR Priority;
    ULONG ShareId;
    UCHAR PduType;
    UCHAR DataType;
    USHORT BodyLength;
    const UCHAR *Body;
    USHORT ControlAction;
} TERMSRV_RDPBCGR_SHARE_DATA_PDU;

#define TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH 8
#define TERMSRV_RDPBCGR_MAX_STATIC_CHANNELS 31

typedef struct _TERMSRV_RDPBCGR_STATIC_CHANNEL
{
    UCHAR Name[TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH];
    ULONG Options;
    SIZE_T Index;
} TERMSRV_RDPBCGR_STATIC_CHANNEL;

typedef struct _TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST
{
    SIZE_T Count;
    TERMSRV_RDPBCGR_STATIC_CHANNEL Channels[TERMSRV_RDPBCGR_MAX_STATIC_CHANNELS];
} TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST;

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseConnectionRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_CONNECTION_REQUEST *Request);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsConnectInitial(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_CONNECT_INITIAL *ConnectInitial);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsErectDomainRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsAttachUserRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsChannelJoinRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_REQUEST *Request);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsSendDataPayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD *SendData);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseSecurityExchangePayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD *SecurityExchange);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseClientInfoPayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD *ClientInfo);

/* Parses the TS_INFO_PACKET at the start of a Client Info PDU payload (the
 * payload TermSrvRdpBcgrParseClientInfoPayload returns). */
TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseInfoPacket(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INFO_PACKET *InfoPacket);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseInputEvents(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INPUT_EVENTS *InputEvents);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseShareDataPdu(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_SHARE_DATA_PDU *ShareData);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseConfirmActiveGeneralFlags(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ USHORT *ExtraFlags);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseSlowPathInputPdu(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INPUT_EVENTS *InputEvents);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseFastPathInputEvents(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_FASTPATH_INPUT_EVENTS *InputEvents);

/*
 * Parses a small scaffold static virtual channel list:
 *   UINT8 count;
 *   CHANNEL_DEF[count] where each entry is 8 name bytes + UINT32LE options.
 *
 * This matches the CS_NET channelDef element shape without claiming to parse
 * the surrounding GCC user data yet.
 */
TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseStaticChannelList(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST *ChannelList);

BOOL
TermSrvRdpBcgrFindStaticChannelByName(
    _In_ const TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST *ChannelList,
    _In_reads_bytes_(NameLength) const CHAR *Name,
    _In_ SIZE_T NameLength,
    _Out_ SIZE_T *ChannelIndex);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteConnectionConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_CONNECTION_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsConnectResponse(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_reads_bytes_(PayloadLength) const UCHAR *Payload,
    _In_ SIZE_T PayloadLength,
    _Out_ SIZE_T *BytesWritten);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsAttachUserConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_ATTACH_USER_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsChannelJoinConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten);

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsSendDataPayload(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD *SendData,
    _Out_ SIZE_T *BytesWritten);

PCSTR
TermSrvRdpBcgrResultName(
    _In_ TERMSRV_RDPBCGR_RESULT Result);
