/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Minimal MS-RDPBCGR connection sequence byte helpers
 */

#include <windows.h>

#include "rdpbcgr.h"

#include <string.h>

#define TPKT_VERSION 0x03
#define TPKT_HEADER_LENGTH 4

#define X224_CR_TPDU 0xE0
#define X224_CC_TPDU 0xD0
#define X224_DT_TPDU 0xF0
#define X224_FIXED_LENGTH 6
#define X224_DATA_LENGTH 2
#define X224_DATA_EOT 0x80

#define RDP_NEGOTIATION_LENGTH 8
#define MCS_SEND_DATA_REQUEST 0x64
#define SECURITY_FLAGS_LENGTH 4
#define SEC_EXCHANGE_PKT 0x00000001
#define SEC_INFO_PKT 0x00000040
#define SEC_LICENSE_PKT 0x00000080
#define SEC_REDIRECTION_PKT 0x00000400
/* The flags that name the kind of PDU behind a basic security header. The
 * other flags (SEC_ENCRYPT, SEC_LICENSE_ENCRYPT_SC, SEC_SECURE_CHECKSUM,
 * SEC_FLAGSHI_VALID, ...) only qualify it (MS-RDPBCGR 2.2.8.1.1.2.1). */
#define SEC_PDU_TYPE_MASK \
    (SEC_EXCHANGE_PKT | SEC_INFO_PKT | SEC_LICENSE_PKT | SEC_REDIRECTION_PKT)
#define INPUT_EVENTS_HEADER_LENGTH 4
#define INPUT_EVENT_LENGTH 12
#define FASTPATH_INPUT_ACTION_FASTPATH 0x00
#define FASTPATH_INPUT_EVENT_SCANCODE 0x00
#define FASTPATH_INPUT_EVENT_MOUSE 0x01
#define FASTPATH_INPUT_EVENT_SYNC 0x03
#define FASTPATH_INPUT_EVENT_UNICODE 0x04
#define FASTPATH_INPUT_EVENT_MOUSEX 0x05
#define SHARE_CONTROL_HEADER_LENGTH 6
#define SHARE_DATA_HEADER_LENGTH 18
#define SHARE_PDU_TYPE_DATA 0x07
#define SHARE_PDU_TYPE_CONFIRM_ACTIVE 0x03
#define CAPSTYPE_GENERAL 0x0001
#define SHARE_DATA_TYPE_CONTROL 0x14
#define SHARE_DATA_TYPE_INPUT 0x1c
#define INPUT_EVENT_MOUSE 0x8001
#define STATIC_CHANNEL_HEADER_LENGTH 1
#define STATIC_CHANNEL_DEF_LENGTH (TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH + 4)

static USHORT
ReadBe16(
    _In_reads_bytes_(2) const UCHAR *Buffer)
{
    return (USHORT)(((USHORT)Buffer[0] << 8) | Buffer[1]);
}

static USHORT
ReadLe16(
    _In_reads_bytes_(2) const UCHAR *Buffer)
{
    return (USHORT)(((USHORT)Buffer[1] << 8) | Buffer[0]);
}

static ULONG
ReadLe32(
    _In_reads_bytes_(4) const UCHAR *Buffer)
{
    return ((ULONG)Buffer[3] << 24) |
           ((ULONG)Buffer[2] << 16) |
           ((ULONG)Buffer[1] << 8) |
           Buffer[0];
}

static VOID
WriteBe16(
    _Out_writes_bytes_(2) UCHAR *Buffer,
    _In_ USHORT Value)
{
    Buffer[0] = (UCHAR)(Value >> 8);
    Buffer[1] = (UCHAR)Value;
}

static VOID
WriteLe16(
    _Out_writes_bytes_(2) UCHAR *Buffer,
    _In_ USHORT Value)
{
    Buffer[0] = (UCHAR)Value;
    Buffer[1] = (UCHAR)(Value >> 8);
}

static VOID
WriteLe32(
    _Out_writes_bytes_(4) UCHAR *Buffer,
    _In_ ULONG Value)
{
    Buffer[0] = (UCHAR)Value;
    Buffer[1] = (UCHAR)(Value >> 8);
    Buffer[2] = (UCHAR)(Value >> 16);
    Buffer[3] = (UCHAR)(Value >> 24);
}

static TERMSRV_RDPBCGR_RESULT
ParseMcsDataBody(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ const UCHAR **Body,
    _Out_ SIZE_T *BodyLength)
{
    SIZE_T PacketLength;
    SIZE_T HeaderLength;
    SIZE_T Offset;

    if (Body == NULL || BodyLength == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    *Body = NULL;
    *BodyLength = 0;

    HeaderLength = TPKT_HEADER_LENGTH + 1 + X224_DATA_LENGTH;
    if (BufferLength < HeaderLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (Buffer[0] != TPKT_VERSION || Buffer[1] != 0)
        return TermSrvRdpBcgrInvalidHeader;

    PacketLength = ReadBe16(&Buffer[2]);
    if (PacketLength < HeaderLength)
        return TermSrvRdpBcgrInvalidLength;

    if (PacketLength > BufferLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (PacketLength != BufferLength)
        return TermSrvRdpBcgrInvalidLength;

    if (Buffer[TPKT_HEADER_LENGTH] != X224_DATA_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    Offset = TPKT_HEADER_LENGTH + 1;
    if (Buffer[Offset] != X224_DT_TPDU ||
        Buffer[Offset + 1] != X224_DATA_EOT)
    {
        return TermSrvRdpBcgrUnsupportedPdu;
    }

    *Body = &Buffer[HeaderLength];
    *BodyLength = PacketLength - HeaderLength;
    return TermSrvRdpBcgrSuccess;
}

static TERMSRV_RDPBCGR_RESULT
WriteMcsDataPdu(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_reads_bytes_(BodyLength) const UCHAR *Body,
    _In_ SIZE_T BodyLength,
    _Out_ SIZE_T *BytesWritten)
{
    SIZE_T PacketLength;
    SIZE_T HeaderLength;

    if (BytesWritten == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    *BytesWritten = 0;

    if (Buffer == NULL || Body == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    HeaderLength = TPKT_HEADER_LENGTH + 1 + X224_DATA_LENGTH;
    if (BodyLength > 0xFFFF - HeaderLength)
        return TermSrvRdpBcgrInvalidLength;

    PacketLength = HeaderLength + BodyLength;
    if (PacketLength > 0xFFFF)
        return TermSrvRdpBcgrInvalidLength;

    if (BufferLength < PacketLength)
        return TermSrvRdpBcgrBufferTooSmall;

    Buffer[0] = TPKT_VERSION;
    Buffer[1] = 0;
    WriteBe16(&Buffer[2], (USHORT)PacketLength);

    Buffer[4] = X224_DATA_LENGTH;
    Buffer[5] = X224_DT_TPDU;
    Buffer[6] = X224_DATA_EOT;
    memcpy(&Buffer[HeaderLength], Body, BodyLength);

    *BytesWritten = PacketLength;
    return TermSrvRdpBcgrSuccess;
}

static BOOL
FindCookieTerminator(
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ SIZE_T Length,
    _Out_ SIZE_T *CookieLength,
    _Out_ SIZE_T *TerminatorLength)
{
    SIZE_T Index;

    for (Index = 0; Index < Length; Index++)
    {
        if (Buffer[Index] == '\n')
        {
            if (Index > 0 && Buffer[Index - 1] == '\r')
            {
                *CookieLength = Index - 1;
                *TerminatorLength = 2;
            }
            else
            {
                *CookieLength = Index;
                *TerminatorLength = 1;
            }

            return TRUE;
        }
    }

    return FALSE;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseConnectionRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_CONNECTION_REQUEST *Request)
{
    SIZE_T PacketLength;
    SIZE_T X224Length;
    SIZE_T Offset;
    SIZE_T Remaining;
    SIZE_T CookieLength;
    SIZE_T TerminatorLength;

    if (Request == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(Request, 0, sizeof(*Request));

    if (BufferLength < TPKT_HEADER_LENGTH + 1)
        return TermSrvRdpBcgrNeedMoreData;

    if (Buffer[0] != TPKT_VERSION || Buffer[1] != 0)
        return TermSrvRdpBcgrInvalidHeader;

    PacketLength = ReadBe16(&Buffer[2]);
    if (PacketLength < TPKT_HEADER_LENGTH + 1)
        return TermSrvRdpBcgrInvalidLength;

    if (PacketLength > BufferLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (PacketLength != BufferLength)
        return TermSrvRdpBcgrInvalidLength;

    X224Length = Buffer[TPKT_HEADER_LENGTH];
    if (X224Length < X224_FIXED_LENGTH ||
        X224Length + TPKT_HEADER_LENGTH + 1 != PacketLength)
    {
        return TermSrvRdpBcgrInvalidLength;
    }

    Offset = TPKT_HEADER_LENGTH + 1;
    if (Buffer[Offset] != X224_CR_TPDU)
        return TermSrvRdpBcgrUnsupportedPdu;

    Request->DestinationReference = ReadBe16(&Buffer[Offset + 1]);
    Request->SourceReference = ReadBe16(&Buffer[Offset + 3]);
    Request->ClassOption = Buffer[Offset + 5];

    Offset += X224_FIXED_LENGTH;
    Remaining = PacketLength - Offset;

    if (Remaining == 0)
        return TermSrvRdpBcgrSuccess;

    if (Remaining >= RDP_NEGOTIATION_LENGTH &&
        Buffer[Offset] == TermSrvRdpBcgrNegRequest)
    {
        goto ParseNegotiationRequest;
    }

    if (!FindCookieTerminator(&Buffer[Offset],
                              Remaining,
                              &CookieLength,
                              &TerminatorLength))
    {
        return TermSrvRdpBcgrInvalidLength;
    }

    Request->Cookie = &Buffer[Offset];
    Request->CookieLength = (USHORT)CookieLength;
    Request->HasCookie = TRUE;

    Offset += CookieLength + TerminatorLength;
    Remaining = PacketLength - Offset;

    if (Remaining == 0)
        return TermSrvRdpBcgrSuccess;

ParseNegotiationRequest:
    if (Remaining != RDP_NEGOTIATION_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    if (Buffer[Offset] != TermSrvRdpBcgrNegRequest)
        return TermSrvRdpBcgrUnsupportedPdu;

    Request->Negotiation.Type = Buffer[Offset];
    Request->Negotiation.Flags = Buffer[Offset + 1];
    Request->Negotiation.Length = ReadLe16(&Buffer[Offset + 2]);
    if (Request->Negotiation.Length != RDP_NEGOTIATION_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    Request->Negotiation.Protocols = ReadLe32(&Buffer[Offset + 4]);
    Request->HasNegotiation = TRUE;
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsConnectInitial(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_CONNECT_INITIAL *ConnectInitial)
{
    TERMSRV_RDPBCGR_RESULT Result;
    SIZE_T BodyLength;
    const UCHAR *Body;

    if (ConnectInitial == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(ConnectInitial, 0, sizeof(*ConnectInitial));

    Result = ParseMcsDataBody(Buffer, BufferLength, &Body, &BodyLength);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    ConnectInitial->Payload = Body;
    ConnectInitial->PayloadLength = BodyLength;
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsErectDomainRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength)
{
    /*
     * MCS ErectDomainRequest (domain-MCSPDU CHOICE index 1). The first octet
     * (0x04) identifies the PDU; the subHeight and subInterval integers that
     * follow are MCS domain parameters the server does not use. Different
     * clients PER-encode those two zero integers slightly differently
     * (mstsc/FreeRDP send 0x04 0x01 0x00 0x01 0x00, aardwolf sends
     * 0x04 0x00 0x01 0x00 0x01), so match on the PDU type and overall length
     * only rather than on the exact body bytes.
     */
    TERMSRV_RDPBCGR_RESULT Result;
    SIZE_T BodyLength;
    const UCHAR *Body;

    Result = ParseMcsDataBody(Buffer, BufferLength, &Body, &BodyLength);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (BodyLength != 5)
        return TermSrvRdpBcgrInvalidLength;

    if (Body[0] != 0x04)
        return TermSrvRdpBcgrUnsupportedPdu;

    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsAttachUserRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength)
{
    TERMSRV_RDPBCGR_RESULT Result;
    SIZE_T BodyLength;
    const UCHAR *Body;

    Result = ParseMcsDataBody(Buffer, BufferLength, &Body, &BodyLength);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (BodyLength != 1)
        return TermSrvRdpBcgrInvalidLength;

    if (Body[0] != 0x28)
        return TermSrvRdpBcgrUnsupportedPdu;

    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsChannelJoinRequest(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_REQUEST *Request)
{
    TERMSRV_RDPBCGR_RESULT Result;
    SIZE_T BodyLength;
    const UCHAR *Body;

    if (Request == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(Request, 0, sizeof(*Request));

    Result = ParseMcsDataBody(Buffer, BufferLength, &Body, &BodyLength);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (BodyLength != 5)
        return TermSrvRdpBcgrInvalidLength;

    if (Body[0] != 0x38)
        return TermSrvRdpBcgrUnsupportedPdu;

    Request->Initiator = ReadBe16(&Body[1]);
    Request->ChannelId = ReadBe16(&Body[3]);
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseMcsSendDataPayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD *SendData)
{
    TERMSRV_RDPBCGR_RESULT Result;
    SIZE_T BodyLength;
    SIZE_T PayloadLength;
    SIZE_T HeaderLength;
    const UCHAR *Body;

    if (SendData == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(SendData, 0, sizeof(*SendData));

    Result = ParseMcsDataBody(Buffer, BufferLength, &Body, &BodyLength);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    /* MCS header: 0x64, initiator(2), channelId(2), priority(1), then the
     * userData length as a PER length determinant (1 byte if < 0x80, otherwise
     * a 2-byte form with the high bit set on the first byte). Earlier code
     * always consumed two length bytes, which rejected the short form emitted
     * by clients whose payload is under 128 bytes (e.g. aardwolf's security
     * exchange) with a spurious InvalidLength. */
    if (BodyLength < 7)
        return TermSrvRdpBcgrInvalidLength;

    if (Body[0] != MCS_SEND_DATA_REQUEST)
        return TermSrvRdpBcgrUnsupportedPdu;

    if (Body[6] & 0x80)
    {
        if (BodyLength < 8)
            return TermSrvRdpBcgrInvalidLength;
        PayloadLength = ((SIZE_T)(Body[6] & 0x7f) << 8) | Body[7];
        HeaderLength = 8;
    }
    else
    {
        PayloadLength = Body[6];
        HeaderLength = 7;
    }

    if (PayloadLength != BodyLength - HeaderLength)
        return TermSrvRdpBcgrInvalidLength;

    SendData->Initiator = ReadBe16(&Body[1]);
    SendData->ChannelId = ReadBe16(&Body[3]);
    SendData->Priority = Body[5];
    SendData->Payload = &Body[HeaderLength];
    SendData->PayloadLength = PayloadLength;
    return TermSrvRdpBcgrSuccess;
}

static TERMSRV_RDPBCGR_RESULT
ParseOpaqueSecurityPayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ ULONG ExpectedFlags,
    _Out_ TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD *Packet)
{
    TERMSRV_RDPBCGR_RESULT Result;
    TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD SendData;
    ULONG Flags;

    if (Packet == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(Packet, 0, sizeof(*Packet));

    Result = TermSrvRdpBcgrParseMcsSendDataPayload(Buffer,
                                                   BufferLength,
                                                   &SendData);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (SendData.PayloadLength < SECURITY_FLAGS_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    /* A client may qualify the PDU with more flags: FreeRDP and mstsc send the
     * Security Exchange PDU with SEC_LICENSE_ENCRYPT_SC (0x0201) and the Client
     * Info PDU with SEC_SECURE_CHECKSUM. Only the PDU-type flags decide. */
    Flags = ReadLe32(SendData.Payload);
    if ((Flags & SEC_PDU_TYPE_MASK) != ExpectedFlags)
        return TermSrvRdpBcgrUnsupportedPdu;

    Packet->Initiator = SendData.Initiator;
    Packet->ChannelId = SendData.ChannelId;
    Packet->Priority = SendData.Priority;
    Packet->Flags = Flags;
    Packet->Payload = &SendData.Payload[SECURITY_FLAGS_LENGTH];
    Packet->PayloadLength = SendData.PayloadLength - SECURITY_FLAGS_LENGTH;
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseSecurityExchangePayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD *SecurityExchange)
{
    return ParseOpaqueSecurityPayload(Buffer,
                                      BufferLength,
                                      SEC_EXCHANGE_PKT,
                                      SecurityExchange);
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseClientInfoPayload(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD *ClientInfo)
{
    return ParseOpaqueSecurityPayload(Buffer,
                                      BufferLength,
                                      SEC_INFO_PKT,
                                      ClientInfo);
}

#define INFO_PACKET_FIXED_LENGTH 18

/* Copies one string field of a TS_INFO_PACKET. Cb excludes the terminator,
 * which is 2 bytes for INFO_UNICODE clients and 1 byte otherwise. */
static TERMSRV_RDPBCGR_RESULT
ParseInfoPacketString(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Inout_ SIZE_T *Offset,
    _In_ USHORT Cb,
    _In_ ULONG Flags,
    _In_ ULONG CodePage,
    _Out_writes_opt_(TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS) WCHAR *Target)
{
    SIZE_T TerminatorLength;
    SIZE_T Index;
    INT Chars;

    TerminatorLength = (Flags & TERMSRV_RDPBCGR_INFO_UNICODE) ? 2 : 1;
    if (Cb > TERMSRV_RDPBCGR_INFO_MAX_FIELD_BYTES)
        return TermSrvRdpBcgrInvalidLength;
    if ((Flags & TERMSRV_RDPBCGR_INFO_UNICODE) && (Cb & 1) != 0)
        return TermSrvRdpBcgrInvalidLength;
    if (BufferLength < *Offset || BufferLength - *Offset < (SIZE_T)Cb + TerminatorLength)
        return TermSrvRdpBcgrInvalidLength;

    if (Target != NULL)
    {
        ZeroMemory(Target, TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS * sizeof(WCHAR));
        if (Flags & TERMSRV_RDPBCGR_INFO_UNICODE)
        {
            for (Index = 0; Index < (SIZE_T)Cb / 2; Index++)
                Target[Index] = (WCHAR)ReadLe16(&Buffer[*Offset + Index * 2]);
        }
        else if (Cb != 0)
        {
            Chars = MultiByteToWideChar(CodePage != 0 ? CodePage : CP_ACP,
                                        0,
                                        (LPCSTR)&Buffer[*Offset],
                                        Cb,
                                        Target,
                                        TERMSRV_RDPBCGR_INFO_MAX_FIELD_CHARS - 1);
            if (Chars <= 0)
                return TermSrvRdpBcgrInvalidHeader;
        }
    }

    *Offset += (SIZE_T)Cb + TerminatorLength;
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseInfoPacket(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INFO_PACKET *InfoPacket)
{
    TERMSRV_RDPBCGR_RESULT Result;
    USHORT CbDomain, CbUserName, CbPassword, CbAlternateShell, CbWorkingDir;
    SIZE_T Offset;

    if (InfoPacket == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    ZeroMemory(InfoPacket, sizeof(*InfoPacket));

    if (Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    if (BufferLength < INFO_PACKET_FIXED_LENGTH)
        return TermSrvRdpBcgrNeedMoreData;

    InfoPacket->CodePage = ReadLe32(&Buffer[0]);
    InfoPacket->Flags = ReadLe32(&Buffer[4]);
    CbDomain = ReadLe16(&Buffer[8]);
    CbUserName = ReadLe16(&Buffer[10]);
    CbPassword = ReadLe16(&Buffer[12]);
    CbAlternateShell = ReadLe16(&Buffer[14]);
    CbWorkingDir = ReadLe16(&Buffer[16]);
    Offset = INFO_PACKET_FIXED_LENGTH;

    Result = ParseInfoPacketString(Buffer, BufferLength, &Offset, CbDomain,
                                   InfoPacket->Flags, InfoPacket->CodePage,
                                   InfoPacket->Domain);
    if (Result == TermSrvRdpBcgrSuccess)
        Result = ParseInfoPacketString(Buffer, BufferLength, &Offset, CbUserName,
                                       InfoPacket->Flags, InfoPacket->CodePage,
                                       InfoPacket->UserName);
    if (Result == TermSrvRdpBcgrSuccess)
        Result = ParseInfoPacketString(Buffer, BufferLength, &Offset, CbPassword,
                                       InfoPacket->Flags, InfoPacket->CodePage,
                                       InfoPacket->Password);
    if (Result == TermSrvRdpBcgrSuccess)
        Result = ParseInfoPacketString(Buffer, BufferLength, &Offset, CbAlternateShell,
                                       InfoPacket->Flags, InfoPacket->CodePage, NULL);
    if (Result == TermSrvRdpBcgrSuccess)
        Result = ParseInfoPacketString(Buffer, BufferLength, &Offset, CbWorkingDir,
                                       InfoPacket->Flags, InfoPacket->CodePage, NULL);

    if (Result != TermSrvRdpBcgrSuccess)
        SecureZeroMemory(InfoPacket, sizeof(*InfoPacket));

    return Result;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseInputEvents(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INPUT_EVENTS *InputEvents)
{
    SIZE_T ExpectedLength;

    if (InputEvents == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(InputEvents, 0, sizeof(*InputEvents));

    if (BufferLength < INPUT_EVENTS_HEADER_LENGTH)
        return TermSrvRdpBcgrNeedMoreData;

    InputEvents->NumberEvents = ReadLe16(Buffer);
    ExpectedLength = INPUT_EVENTS_HEADER_LENGTH +
                     (SIZE_T)InputEvents->NumberEvents * INPUT_EVENT_LENGTH;
    if (ExpectedLength < INPUT_EVENTS_HEADER_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    if (BufferLength < ExpectedLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (BufferLength != ExpectedLength)
        return TermSrvRdpBcgrInvalidLength;

    if (InputEvents->NumberEvents > TERMSRV_RDPBCGR_MAX_INPUT_EVENTS)
        return TermSrvRdpBcgrUnsupportedPdu;

    /* TS_INPUT_EVENT: eventTime(4) messageType(2) then 6 bytes whose meaning
     * depends on the type: flags + keyCode/unicode for keyboard events,
     * pointerFlags + x + y for mouse events (MS-RDPBCGR 2.2.8.1.1.3.1.1). */
    {
        USHORT Index;

        for (Index = 0; Index < InputEvents->NumberEvents; Index++)
        {
            const UCHAR *Event = &Buffer[INPUT_EVENTS_HEADER_LENGTH + (SIZE_T)Index * INPUT_EVENT_LENGTH];
            TERMSRV_RDPBCGR_INPUT_EVENT *Out = &InputEvents->Events[Index];

            Out->EventType = ReadLe16(&Event[4]);
            Out->Flags = ReadLe16(&Event[6]);
            Out->KeyCode = ReadLe16(&Event[8]);
            Out->PointerX = ReadLe16(&Event[8]);
            Out->PointerY = ReadLe16(&Event[10]);
        }
    }

    if (InputEvents->NumberEvents != 0)
    {
        InputEvents->FirstEventTime = ReadLe32(&Buffer[4]);
        InputEvents->FirstMessageType = ReadLe16(&Buffer[8]);
        InputEvents->FirstDeviceFlags = ReadLe16(&Buffer[10]);
        if (InputEvents->FirstMessageType == INPUT_EVENT_MOUSE)
        {
            InputEvents->FirstPointerX = ReadLe16(&Buffer[12]);
            InputEvents->FirstPointerY = ReadLe16(&Buffer[14]);
        }
        else
        {
            InputEvents->FirstKeyboardCode = ReadLe16(&Buffer[12]);
        }
    }

    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseShareDataPdu(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_SHARE_DATA_PDU *ShareData)
{
    TERMSRV_RDPBCGR_RESULT Result;
    TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD SendData;
    const UCHAR *Payload;
    USHORT ShareLength;
    USHORT RawPduType;
    USHORT BodyLength;

    if (ShareData == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(ShareData, 0, sizeof(*ShareData));

    Result = TermSrvRdpBcgrParseMcsSendDataPayload(Buffer,
                                                   BufferLength,
                                                   &SendData);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (SendData.PayloadLength < SHARE_CONTROL_HEADER_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    Payload = SendData.Payload;
    ShareLength = ReadLe16(Payload);
    RawPduType = ReadLe16(&Payload[2]);
    if (ShareLength < SHARE_CONTROL_HEADER_LENGTH ||
        ShareLength > SendData.PayloadLength)
    {
        return TermSrvRdpBcgrInvalidLength;
    }

    ShareData->Initiator = SendData.Initiator;
    ShareData->ChannelId = SendData.ChannelId;
    ShareData->Priority = SendData.Priority;
    ShareData->PduType = (UCHAR)(RawPduType & 0x0f);

    if (ShareData->PduType != SHARE_PDU_TYPE_DATA)
        return TermSrvRdpBcgrSuccess;

    if (ShareLength < SHARE_DATA_HEADER_LENGTH)
        return TermSrvRdpBcgrInvalidLength;

    /* The body runs to the end of the share control PDU (totalLength). The
     * uncompressedLength field is not a reliable length: clients disagree on
     * what it counts (aardwolf sends totalLength, others the body plus 4),
     * and Windows does not use it for uncompressed PDUs either. */
    BodyLength = (USHORT)(ShareLength - SHARE_DATA_HEADER_LENGTH);

    ShareData->ShareId = ReadLe32(&Payload[6]);
    ShareData->DataType = Payload[14];
    ShareData->BodyLength = BodyLength;
    ShareData->Body = &Payload[SHARE_DATA_HEADER_LENGTH];
    if (ShareData->DataType == SHARE_DATA_TYPE_CONTROL && BodyLength >= 2)
        ShareData->ControlAction = ReadLe16(ShareData->Body);

    return TermSrvRdpBcgrSuccess;
}

/* Confirm Active PDU (MS-RDPBCGR 2.2.1.13.2): return the extraFlags of the
 * client's General Capability Set (2.2.7.1.1), or 0 when it has none. */
TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseConfirmActiveGeneralFlags(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ USHORT *ExtraFlags)
{
    TERMSRV_RDPBCGR_RESULT Result;
    TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD SendData;
    const UCHAR *Payload;
    SIZE_T ShareLength;
    SIZE_T Offset;
    USHORT SourceLength;
    USHORT CapsCount;
    USHORT Index;

    if (ExtraFlags == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    *ExtraFlags = 0;

    Result = TermSrvRdpBcgrParseMcsSendDataPayload(Buffer, BufferLength, &SendData);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    Payload = SendData.Payload;
    if (SendData.PayloadLength < SHARE_CONTROL_HEADER_LENGTH + 10)
        return TermSrvRdpBcgrInvalidLength;

    ShareLength = ReadLe16(Payload);
    if (ShareLength > SendData.PayloadLength ||
        (ReadLe16(&Payload[2]) & 0x0f) != SHARE_PDU_TYPE_CONFIRM_ACTIVE)
    {
        return TermSrvRdpBcgrInvalidHeader;
    }

    /* shareId(4) originatorId(2) lengthSourceDescriptor(2)
     * lengthCombinedCapabilities(2) sourceDescriptor numberCapabilities(2)
     * pad2Octets(2) capabilitySets */
    SourceLength = ReadLe16(&Payload[SHARE_CONTROL_HEADER_LENGTH + 6]);
    Offset = SHARE_CONTROL_HEADER_LENGTH + 10 + SourceLength;
    if (Offset + 4 > ShareLength)
        return TermSrvRdpBcgrInvalidLength;

    CapsCount = ReadLe16(&Payload[Offset]);
    Offset += 4;
    for (Index = 0; Index < CapsCount; Index++)
    {
        USHORT CapsType;
        USHORT CapsLength;

        if (Offset + 4 > ShareLength)
            return TermSrvRdpBcgrInvalidLength;

        CapsType = ReadLe16(&Payload[Offset]);
        CapsLength = ReadLe16(&Payload[Offset + 2]);
        if (CapsLength < 4 || Offset + CapsLength > ShareLength)
            return TermSrvRdpBcgrInvalidLength;

        if (CapsType == CAPSTYPE_GENERAL && CapsLength >= 16)
        {
            *ExtraFlags = ReadLe16(&Payload[Offset + 14]);
            return TermSrvRdpBcgrSuccess;
        }

        Offset += CapsLength;
    }

    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseSlowPathInputPdu(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_INPUT_EVENTS *InputEvents)
{
    TERMSRV_RDPBCGR_RESULT Result;
    TERMSRV_RDPBCGR_SHARE_DATA_PDU ShareData;

    if (InputEvents == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(InputEvents, 0, sizeof(*InputEvents));

    Result = TermSrvRdpBcgrParseShareDataPdu(Buffer,
                                            BufferLength,
                                            &ShareData);
    if (Result != TermSrvRdpBcgrSuccess)
        return Result;

    if (ShareData.PduType != SHARE_PDU_TYPE_DATA ||
        ShareData.DataType != SHARE_DATA_TYPE_INPUT)
    {
        return TermSrvRdpBcgrUnsupportedPdu;
    }

    return TermSrvRdpBcgrParseInputEvents(ShareData.Body,
                                          ShareData.BodyLength,
                                          InputEvents);
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseFastPathInputEvents(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_FASTPATH_INPUT_EVENTS *InputEvents)
{
    SIZE_T Offset;
    SIZE_T PacketLength;
    UCHAR EventCount;
    UINT Index;

    if (InputEvents == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(InputEvents, 0, sizeof(*InputEvents));

    if (BufferLength < 2)
        return TermSrvRdpBcgrNeedMoreData;

    if ((Buffer[0] & 0x03) != FASTPATH_INPUT_ACTION_FASTPATH)
        return TermSrvRdpBcgrUnsupportedPdu;

    EventCount = (Buffer[0] >> 2) & 0x0f;

    Offset = 2;
    PacketLength = Buffer[1];
    if (Buffer[1] & 0x80)
    {
        if (BufferLength < 3)
            return TermSrvRdpBcgrNeedMoreData;

        PacketLength = (((SIZE_T)Buffer[1] & 0x7f) << 8) | Buffer[2];
        Offset = 3;
    }

    if (PacketLength < Offset)
        return TermSrvRdpBcgrInvalidLength;

    if (PacketLength > BufferLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (PacketLength != BufferLength)
        return TermSrvRdpBcgrInvalidLength;

    /* More than 15 events: numEvents in the header is 0 and the count follows
     * the header in a byte of its own (MS-RDPBCGR 2.2.8.1.2). */
    if (EventCount == 0)
    {
        if (Offset >= PacketLength)
            return TermSrvRdpBcgrInvalidLength;

        EventCount = Buffer[Offset++];
        if (EventCount == 0)
            return TermSrvRdpBcgrInvalidLength;
    }

    InputEvents->NumberEvents = EventCount;

    for (Index = 0; Index < EventCount; Index++)
    {
        UCHAR EventHeader;
        UCHAR EventCode;
        SIZE_T EventPayloadLength;

        if (Offset >= PacketLength)
            return TermSrvRdpBcgrInvalidLength;

        EventHeader = Buffer[Offset++];
        EventCode = EventHeader >> 5;
        switch (EventCode)
        {
            case FASTPATH_INPUT_EVENT_SCANCODE:
                EventPayloadLength = 1;
                break;

            case FASTPATH_INPUT_EVENT_SYNC:
                EventPayloadLength = 0;
                break;

            case FASTPATH_INPUT_EVENT_UNICODE:
                EventPayloadLength = 2;
                break;

            case FASTPATH_INPUT_EVENT_MOUSE:
            case FASTPATH_INPUT_EVENT_MOUSEX:
                EventPayloadLength = 6;
                break;

            default:
                return TermSrvRdpBcgrUnsupportedPdu;
        }

        if (Offset + EventPayloadLength > PacketLength)
            return TermSrvRdpBcgrNeedMoreData;

        {
            TERMSRV_RDPBCGR_INPUT_EVENT *Out = &InputEvents->Events[Index];

            Out->EventType = EventCode;
            Out->Flags = EventHeader & 0x1f;
            if (EventCode == FASTPATH_INPUT_EVENT_MOUSE ||
                EventCode == FASTPATH_INPUT_EVENT_MOUSEX)
            {
                Out->Flags = ReadLe16(&Buffer[Offset]);
                Out->PointerX = ReadLe16(&Buffer[Offset + 2]);
                Out->PointerY = ReadLe16(&Buffer[Offset + 4]);
            }
            else if (EventCode == FASTPATH_INPUT_EVENT_SCANCODE)
            {
                Out->KeyCode = Buffer[Offset];
            }
            else if (EventCode == FASTPATH_INPUT_EVENT_UNICODE)
            {
                Out->KeyCode = ReadLe16(&Buffer[Offset]);
            }
        }

        if (Index == 0)
        {
            InputEvents->FirstEventCode = EventCode;
            InputEvents->FirstEventFlags = EventHeader & 0x1f;
            if (EventCode == FASTPATH_INPUT_EVENT_MOUSE ||
                EventCode == FASTPATH_INPUT_EVENT_MOUSEX)
            {
                InputEvents->FirstEventFlags = ReadLe16(&Buffer[Offset]);
                InputEvents->FirstPointerX = ReadLe16(&Buffer[Offset + 2]);
                InputEvents->FirstPointerY = ReadLe16(&Buffer[Offset + 4]);
            }
            else if (EventCode == FASTPATH_INPUT_EVENT_SCANCODE)
            {
                InputEvents->FirstKeyboardCode = Buffer[Offset];
            }
        }

        Offset += EventPayloadLength;
    }

    return (Offset == PacketLength) ? TermSrvRdpBcgrSuccess : TermSrvRdpBcgrInvalidLength;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrParseStaticChannelList(
    _In_reads_bytes_(BufferLength) const UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _Out_ TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST *ChannelList)
{
    SIZE_T Count;
    SIZE_T ExpectedLength;
    SIZE_T Offset;
    SIZE_T Index;

    if (ChannelList == NULL || Buffer == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    memset(ChannelList, 0, sizeof(*ChannelList));

    if (BufferLength < STATIC_CHANNEL_HEADER_LENGTH)
        return TermSrvRdpBcgrNeedMoreData;

    Count = Buffer[0];
    if (Count > TERMSRV_RDPBCGR_MAX_STATIC_CHANNELS)
        return TermSrvRdpBcgrInvalidLength;

    ExpectedLength = STATIC_CHANNEL_HEADER_LENGTH + Count * STATIC_CHANNEL_DEF_LENGTH;
    if (BufferLength < ExpectedLength)
        return TermSrvRdpBcgrNeedMoreData;

    if (BufferLength != ExpectedLength)
        return TermSrvRdpBcgrInvalidLength;

    ChannelList->Count = Count;
    Offset = STATIC_CHANNEL_HEADER_LENGTH;

    for (Index = 0; Index < Count; Index++)
    {
        memcpy(ChannelList->Channels[Index].Name,
               &Buffer[Offset],
               TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH);
        Offset += TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH;

        ChannelList->Channels[Index].Options = ReadLe32(&Buffer[Offset]);
        ChannelList->Channels[Index].Index = Index;
        Offset += 4;
    }

    return TermSrvRdpBcgrSuccess;
}

static BOOL
StaticChannelNameEquals(
    _In_reads_bytes_(TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH) const UCHAR *ChannelName,
    _In_reads_bytes_(NameLength) const CHAR *Name,
    _In_ SIZE_T NameLength)
{
    SIZE_T Index;

    if (ChannelName == NULL || Name == NULL ||
        NameLength > TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH)
    {
        return FALSE;
    }

    if (memcmp(ChannelName, Name, NameLength) != 0)
        return FALSE;

    for (Index = NameLength;
         Index < TERMSRV_RDPBCGR_STATIC_CHANNEL_NAME_LENGTH;
         Index++)
    {
        if (ChannelName[Index] != '\0')
            return FALSE;
    }

    return TRUE;
}

BOOL
TermSrvRdpBcgrFindStaticChannelByName(
    _In_ const TERMSRV_RDPBCGR_STATIC_CHANNEL_LIST *ChannelList,
    _In_reads_bytes_(NameLength) const CHAR *Name,
    _In_ SIZE_T NameLength,
    _Out_ SIZE_T *ChannelIndex)
{
    SIZE_T Index;

    if (ChannelIndex == NULL)
        return FALSE;

    *ChannelIndex = 0;

    if (ChannelList == NULL || Name == NULL)
        return FALSE;

    for (Index = 0; Index < ChannelList->Count; Index++)
    {
        if (StaticChannelNameEquals(ChannelList->Channels[Index].Name,
                                    Name,
                                    NameLength))
        {
            *ChannelIndex = ChannelList->Channels[Index].Index;
            return TRUE;
        }
    }

    return FALSE;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteConnectionConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_CONNECTION_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten)
{
    SIZE_T PacketLength;
    SIZE_T X224Length;
    SIZE_T Offset;

    if (BytesWritten == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    *BytesWritten = 0;

    if (Buffer == NULL || Confirm == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    X224Length = X224_FIXED_LENGTH;
    if (Confirm->HasNegotiation)
    {
        if (Confirm->Negotiation.Length != RDP_NEGOTIATION_LENGTH ||
            (Confirm->Negotiation.Type != TermSrvRdpBcgrNegResponse &&
             Confirm->Negotiation.Type != TermSrvRdpBcgrNegFailure))
        {
            return TermSrvRdpBcgrInvalidLength;
        }

        X224Length += RDP_NEGOTIATION_LENGTH;
    }

    PacketLength = TPKT_HEADER_LENGTH + 1 + X224Length;
    if (PacketLength > 0xFFFF || X224Length > 0xFF)
        return TermSrvRdpBcgrInvalidLength;

    if (BufferLength < PacketLength)
        return TermSrvRdpBcgrBufferTooSmall;

    Buffer[0] = TPKT_VERSION;
    Buffer[1] = 0;
    WriteBe16(&Buffer[2], (USHORT)PacketLength);

    Buffer[4] = (UCHAR)X224Length;
    Offset = 5;
    Buffer[Offset] = X224_CC_TPDU;
    WriteBe16(&Buffer[Offset + 1], Confirm->DestinationReference);
    WriteBe16(&Buffer[Offset + 3], Confirm->SourceReference);
    Buffer[Offset + 5] = Confirm->ClassOption;
    Offset += X224_FIXED_LENGTH;

    if (Confirm->HasNegotiation)
    {
        Buffer[Offset] = Confirm->Negotiation.Type;
        Buffer[Offset + 1] = Confirm->Negotiation.Flags;
        WriteLe16(&Buffer[Offset + 2], Confirm->Negotiation.Length);
        WriteLe32(&Buffer[Offset + 4], Confirm->Negotiation.Protocols);
    }

    *BytesWritten = PacketLength;
    return TermSrvRdpBcgrSuccess;
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsConnectResponse(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_reads_bytes_(PayloadLength) const UCHAR *Payload,
    _In_ SIZE_T PayloadLength,
    _Out_ SIZE_T *BytesWritten)
{
    return WriteMcsDataPdu(Buffer,
                           BufferLength,
                           Payload,
                           PayloadLength,
                           BytesWritten);
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsAttachUserConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_ATTACH_USER_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten)
{
    UCHAR Body[4];

    if (Confirm == NULL)
    {
        if (BytesWritten != NULL)
            *BytesWritten = 0;
        return TermSrvRdpBcgrInvalidHeader;
    }

    Body[0] = 0x2e;
    Body[1] = 0x00;
    WriteBe16(&Body[2], Confirm->UserChannelId);

    return WriteMcsDataPdu(Buffer,
                           BufferLength,
                           Body,
                           sizeof(Body),
                           BytesWritten);
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsChannelJoinConfirm(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_CHANNEL_JOIN_CONFIRM *Confirm,
    _Out_ SIZE_T *BytesWritten)
{
    UCHAR Body[8];

    if (Confirm == NULL)
    {
        if (BytesWritten != NULL)
            *BytesWritten = 0;
        return TermSrvRdpBcgrInvalidHeader;
    }

    Body[0] = 0x3e;
    Body[1] = 0x00;
    WriteBe16(&Body[2], Confirm->Initiator);
    WriteBe16(&Body[4], Confirm->RequestedChannelId);
    WriteBe16(&Body[6], Confirm->ConfirmedChannelId);

    return WriteMcsDataPdu(Buffer,
                           BufferLength,
                           Body,
                           sizeof(Body),
                           BytesWritten);
}

TERMSRV_RDPBCGR_RESULT
TermSrvRdpBcgrWriteMcsSendDataPayload(
    _Out_writes_bytes_to_(BufferLength, *BytesWritten) UCHAR *Buffer,
    _In_ SIZE_T BufferLength,
    _In_ const TERMSRV_RDPBCGR_MCS_SEND_DATA_PAYLOAD *SendData,
    _Out_ SIZE_T *BytesWritten)
{
    SIZE_T BodyLength;
    SIZE_T PacketLength;
    SIZE_T HeaderLength;
    SIZE_T LengthBytes;

    if (BytesWritten == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    *BytesWritten = 0;

    if (Buffer == NULL || SendData == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    if (SendData->PayloadLength != 0 && SendData->Payload == NULL)
        return TermSrvRdpBcgrInvalidHeader;

    HeaderLength = TPKT_HEADER_LENGTH + 1 + X224_DATA_LENGTH;
    if (SendData->PayloadLength > 0xFFFF ||
        SendData->PayloadLength > 0xFFFF - HeaderLength - 8)
    {
        return TermSrvRdpBcgrInvalidLength;
    }

    /* userData length is a PER length determinant: one byte below 0x80,
     * otherwise two bytes with the high bit set (and at most 0x3fff). */
    if (SendData->PayloadLength > 0x3fff)
        return TermSrvRdpBcgrInvalidLength;

    LengthBytes = (SendData->PayloadLength < 0x80) ? 1 : 2;
    BodyLength = 6 + LengthBytes + SendData->PayloadLength;
    PacketLength = HeaderLength + BodyLength;
    if (BufferLength < PacketLength)
        return TermSrvRdpBcgrBufferTooSmall;

    Buffer[0] = TPKT_VERSION;
    Buffer[1] = 0;
    WriteBe16(&Buffer[2], (USHORT)PacketLength);

    Buffer[4] = X224_DATA_LENGTH;
    Buffer[5] = X224_DT_TPDU;
    Buffer[6] = X224_DATA_EOT;

    Buffer[7] = MCS_SEND_DATA_REQUEST;
    WriteBe16(&Buffer[8], SendData->Initiator);
    WriteBe16(&Buffer[10], SendData->ChannelId);
    Buffer[12] = SendData->Priority;
    if (LengthBytes == 1)
        Buffer[13] = (UCHAR)SendData->PayloadLength;
    else
        WriteBe16(&Buffer[13], (USHORT)(0x8000 | SendData->PayloadLength));
    if (SendData->PayloadLength != 0)
        memcpy(&Buffer[13 + LengthBytes], SendData->Payload, SendData->PayloadLength);

    *BytesWritten = PacketLength;
    return TermSrvRdpBcgrSuccess;
}

PCSTR
TermSrvRdpBcgrResultName(
    _In_ TERMSRV_RDPBCGR_RESULT Result)
{
    switch (Result)
    {
        case TermSrvRdpBcgrSuccess: return "Success";
        case TermSrvRdpBcgrNeedMoreData: return "NeedMoreData";
        case TermSrvRdpBcgrBufferTooSmall: return "BufferTooSmall";
        case TermSrvRdpBcgrInvalidHeader: return "InvalidHeader";
        case TermSrvRdpBcgrInvalidLength: return "InvalidLength";
        case TermSrvRdpBcgrUnsupportedPdu: return "UnsupportedPdu";
        default: return "Unknown";
    }
}
