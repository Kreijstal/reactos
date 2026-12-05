/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Unit tests for the RDP wire parsers and standard security
 *              against the PDUs real clients send
 */

#include <apitest.h>
#include "rdpbcgr.h"
#include "rdpcrypt.h"

/* FreeRDP and mstsc send the Security Exchange PDU with
 * SEC_EXCHANGE_PKT | SEC_LICENSE_ENCRYPT_SC (0x0201). */
static VOID
TestSecurityExchangeWithLicenseFlag(VOID)
{
    static const UCHAR SecurityExchange[] =
    {
        0x03, 0x00, 0x00, 0x16,
        0x02, 0xf0, 0x80,
        0x64, 0x03, 0xe9, 0x03, 0xeb, 0x70, 0x08,
        0x01, 0x02, 0x00, 0x00, 0xaa, 0xbb, 0xcc, 0xdd
    };
    static const UCHAR InfoNotExchange[] =
    {
        0x03, 0x00, 0x00, 0x16,
        0x02, 0xf0, 0x80,
        0x64, 0x03, 0xe9, 0x03, 0xeb, 0x70, 0x08,
        0x40, 0x02, 0x00, 0x00, 0xaa, 0xbb, 0xcc, 0xdd
    };
    TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD Parsed;

    ok(TermSrvRdpBcgrParseSecurityExchangePayload(SecurityExchange,
                                                  sizeof(SecurityExchange),
                                                  &Parsed) == TermSrvRdpBcgrSuccess,
       "Security Exchange with SEC_LICENSE_ENCRYPT_SC should parse\n");
    ok(Parsed.Flags == 0x0201, "Unexpected flags 0x%lx\n", Parsed.Flags);
    ok(Parsed.PayloadLength == 4, "Unexpected payload length %Iu\n", Parsed.PayloadLength);
    ok(TermSrvRdpBcgrParseSecurityExchangePayload(InfoNotExchange,
                                                  sizeof(InfoNotExchange),
                                                  &Parsed) == TermSrvRdpBcgrUnsupportedPdu,
       "A Client Info PDU is not a Security Exchange PDU\n");
}

/* aardwolf sets uncompressedLength to the whole PDU (22 for a Synchronize
 * PDU whose body is 4 bytes); the body still ends at totalLength. */
static VOID
TestShareDataUncompressedLength(VOID)
{
    static const UCHAR Synchronize[] =
    {
        0x03, 0x00, 0x00, 0x24,
        0x02, 0xf0, 0x80,
        0x64, 0x03, 0xe9, 0x03, 0xeb, 0x70, 0x16,
        0x16, 0x00, 0x17, 0x00, 0xeb, 0x03,
        0xea, 0x03, 0x01, 0x00, 0x00, 0x02,
        0x16, 0x00,
        0x1f, 0x00, 0x00, 0x00,
        0x01, 0x00, 0xeb, 0x03
    };
    static const UCHAR RequestControl[] =
    {
        0x03, 0x00, 0x00, 0x28,
        0x02, 0xf0, 0x80,
        0x64, 0x03, 0xe9, 0x03, 0xeb, 0x70, 0x1a,
        0x1a, 0x00, 0x17, 0x00, 0xeb, 0x03,
        0xea, 0x03, 0x01, 0x00, 0x00, 0x02,
        0x1a, 0x00,
        0x14, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    TERMSRV_RDPBCGR_SHARE_DATA_PDU ShareData;

    ok(TermSrvRdpBcgrParseShareDataPdu(Synchronize, sizeof(Synchronize), &ShareData) == TermSrvRdpBcgrSuccess,
       "Synchronize PDU should parse\n");
    ok(ShareData.DataType == 0x1f, "Unexpected data type 0x%x\n", ShareData.DataType);
    ok(ShareData.BodyLength == 4, "Unexpected body length %u\n", ShareData.BodyLength);

    ok(TermSrvRdpBcgrParseShareDataPdu(RequestControl, sizeof(RequestControl), &ShareData) == TermSrvRdpBcgrSuccess,
       "Request Control PDU should parse\n");
    ok(ShareData.DataType == 0x14, "Unexpected data type 0x%x\n", ShareData.DataType);
    ok(ShareData.ControlAction == 1, "Unexpected control action %u\n", ShareData.ControlAction);
    ok(ShareData.BodyLength == 8, "Unexpected body length %u\n", ShareData.BodyLength);
}

/* Every event of a PDU has to reach the session, not only the first. */
static VOID
TestInputEventArrays(VOID)
{
    /* Fast path: key down + key up of 'A', then a click (3 events). */
    static const UCHAR FastPath[] =
    {
        0x0c, 0x0d,
        0x00, 0x1e,
        0x01, 0x1e,
        0x20, 0x00, 0x90, 0x10, 0x00, 0x20, 0x00
    };
    /* Fast path, 16 events: numEvents is 0 and the count follows. */
    UCHAR FastPathMany[3 + 16 * 2];
    /* Slow path: scancode down, then a mouse move. */
    static const UCHAR SlowPath[] =
    {
        0x03, 0x00, 0x00, 0x3c,
        0x02, 0xf0, 0x80,
        0x64, 0x03, 0xe9, 0x03, 0xeb, 0x70, 0x2e,
        0x2e, 0x00, 0x17, 0x00, 0xeb, 0x03,
        0xea, 0x03, 0x01, 0x00, 0x00, 0x02,
        0x1c, 0x00,
        0x1c, 0x00, 0x00, 0x00,
        0x02, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x80, 0x00, 0x08, 0x34, 0x12, 0x78, 0x56
    };
    TERMSRV_RDPBCGR_FASTPATH_INPUT_EVENTS Fast;
    TERMSRV_RDPBCGR_INPUT_EVENTS Slow;
    ULONG Index;

    ok(TermSrvRdpBcgrParseFastPathInputEvents(FastPath, sizeof(FastPath), &Fast) == TermSrvRdpBcgrSuccess,
       "Three-event fast-path PDU should parse\n");
    ok(Fast.NumberEvents == 3, "Unexpected event count %u\n", Fast.NumberEvents);
    ok(Fast.Events[0].EventType == 0 && Fast.Events[0].KeyCode == 0x1e && Fast.Events[0].Flags == 0,
       "Unexpected event 0: type %u key 0x%x flags 0x%x\n",
       Fast.Events[0].EventType, Fast.Events[0].KeyCode, Fast.Events[0].Flags);
    ok(Fast.Events[1].EventType == 0 && Fast.Events[1].KeyCode == 0x1e && Fast.Events[1].Flags == 1,
       "Unexpected event 1: type %u key 0x%x flags 0x%x\n",
       Fast.Events[1].EventType, Fast.Events[1].KeyCode, Fast.Events[1].Flags);
    ok(Fast.Events[2].EventType == 1 && Fast.Events[2].Flags == 0x9000 &&
       Fast.Events[2].PointerX == 0x10 && Fast.Events[2].PointerY == 0x20,
       "Unexpected event 2: type %u flags 0x%x x %u y %u\n",
       Fast.Events[2].EventType, Fast.Events[2].Flags, Fast.Events[2].PointerX, Fast.Events[2].PointerY);

    FastPathMany[0] = 0x00;
    FastPathMany[1] = sizeof(FastPathMany);
    FastPathMany[2] = 16;
    for (Index = 0; Index < 16; Index++)
    {
        FastPathMany[3 + Index * 2] = (Index & 1) ? 0x01 : 0x00;
        FastPathMany[4 + Index * 2] = (UCHAR)(0x10 + Index / 2);
    }
    ok(TermSrvRdpBcgrParseFastPathInputEvents(FastPathMany, sizeof(FastPathMany), &Fast) == TermSrvRdpBcgrSuccess,
       "Fast-path PDU with more than 15 events should parse\n");
    ok(Fast.NumberEvents == 16, "Unexpected event count %u\n", Fast.NumberEvents);
    ok(Fast.Events[15].KeyCode == 0x17 && Fast.Events[15].Flags == 1,
       "Unexpected last event key 0x%x flags 0x%x\n", Fast.Events[15].KeyCode, Fast.Events[15].Flags);

    ok(TermSrvRdpBcgrParseSlowPathInputPdu(SlowPath, sizeof(SlowPath), &Slow) == TermSrvRdpBcgrSuccess,
       "Two-event slow-path PDU should parse\n");
    ok(Slow.NumberEvents == 2, "Unexpected event count %u\n", Slow.NumberEvents);
    ok(Slow.Events[0].EventType == 0x0004 && Slow.Events[0].KeyCode == 0x1e && Slow.Events[0].Flags == 0,
       "Unexpected slow event 0: type 0x%x key 0x%x flags 0x%x\n",
       Slow.Events[0].EventType, Slow.Events[0].KeyCode, Slow.Events[0].Flags);
    ok(Slow.Events[1].EventType == 0x8001 && Slow.Events[1].Flags == 0x0800 &&
       Slow.Events[1].PointerX == 0x1234 && Slow.Events[1].PointerY == 0x5678,
       "Unexpected slow event 1: type 0x%x flags 0x%x x 0x%x y 0x%x\n",
       Slow.Events[1].EventType, Slow.Events[1].Flags, Slow.Events[1].PointerX, Slow.Events[1].PointerY);
}

/* RDP standard security, client to server. The vectors were made with an
 * independent implementation of MS-RDPBCGR 5.3 that also decrypts FreeRDP
 * and aardwolf traffic to this server. */
static VOID
TestStandardSecurityUnwrap(VOID)
{
    static const UCHAR ServerRandom[] =
    {
        0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x8b,
        0x8c, 0x8d, 0x8e, 0x8f, 0x90, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97,
        0x98, 0x99, 0x9a, 0x9b, 0x9c, 0x9d, 0x9e, 0x9f
    };
    /* Client random 01 02 .. 20 encrypted with the server's public key. */
    static const UCHAR SecurityExchange[] =
    {
        0x48, 0x00, 0x00, 0x00, 0x14, 0xd5, 0xe7, 0xd9, 0x36, 0x88, 0x20, 0x18,
        0x24, 0xfa, 0x84, 0x66, 0x87, 0xa5, 0x4a, 0x8e, 0xf8, 0x8a, 0x09, 0xce,
        0xbd, 0x83, 0x24, 0x42, 0xbb, 0xb5, 0xca, 0xc2, 0xc6, 0x3e, 0xb5, 0x30,
        0x82, 0x42, 0x62, 0xc3, 0x5c, 0x83, 0xec, 0xb3, 0xa4, 0x1b, 0x22, 0xf3,
        0x78, 0xf3, 0xc3, 0xe4, 0xd5, 0x20, 0x40, 0x88, 0x87, 0xf1, 0x55, 0x2b,
        0xf1, 0x43, 0x6e, 0xaf, 0x8e, 0xb8, 0x8a, 0x37, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    /* SEC_INFO_PKT | SEC_ENCRYPT | SEC_SECURE_CHECKSUM; the plaintext starts
     * with CodePage 0x409, whose bit 3 looks like SEC_ENCRYPT. */
    static const UCHAR EncryptedClientInfo[] =
    {
        0x03, 0x00, 0x00, 0x22, 0x02, 0xf0, 0x80, 0x64, 0x03, 0xe9, 0x03, 0xeb,
        0x70, 0x14, 0x48, 0x08, 0x00, 0x00, 0x0a, 0xf8, 0xd6, 0xee, 0x5f, 0x45,
        0x90, 0x73, 0x96, 0xb4, 0x30, 0x70, 0x63, 0x5f, 0x60, 0x70
    };
    static const UCHAR ClientInfoPlain[] = { 0x09, 0x04, 0x00, 0x00, 0x33, 0x01, 0x00, 0x00 };
    /* The next PDU in the RC4 stream: a Synchronize PDU. */
    static const UCHAR EncryptedSynchronize[] =
    {
        0x03, 0x00, 0x00, 0x30, 0x02, 0xf0, 0x80, 0x64, 0x03, 0xe9, 0x03, 0xeb,
        0x70, 0x22, 0x08, 0x00, 0x00, 0x00, 0xc2, 0x39, 0x27, 0x32, 0xc2, 0x80,
        0x93, 0x15, 0xe4, 0xf7, 0xdb, 0xe8, 0x97, 0x0a, 0xb6, 0x0b, 0x5f, 0x47,
        0xcb, 0xb8, 0x25, 0xca, 0xa4, 0x48, 0x59, 0xa0, 0xb6, 0x7a, 0xbf, 0x49
    };
    static const UCHAR SynchronizePlain[] =
    {
        0x16, 0x00, 0x17, 0x00, 0xe9, 0x03, 0xe9, 0x03, 0x01, 0x00, 0x00, 0x02,
        0x16, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x01, 0x00, 0xe9, 0x03
    };
    TERMSRV_RDP_CRYPT Crypt;
    UCHAR Packet[64];
    SIZE_T Length;
    TERMSRV_RDPBCGR_OPAQUE_SECURITY_PAYLOAD ClientInfo;
    TERMSRV_RDPBCGR_SHARE_DATA_PDU ShareData;

    TermSrvCryptInit(&Crypt);
    CopyMemory(Crypt.ServerRandom, ServerRandom, sizeof(ServerRandom));
    ok(TermSrvCryptCompleteKeyExchange(&Crypt, SecurityExchange, sizeof(SecurityExchange)),
       "Key exchange failed\n");

    /* The Client Info PDU keeps its security header, minus SEC_ENCRYPT. */
    CopyMemory(Packet, EncryptedClientInfo, sizeof(EncryptedClientInfo));
    Length = sizeof(EncryptedClientInfo);
    ok(TermSrvCryptUnwrapInbound(&Crypt, Packet, &Length), "Client Info unwrap failed\n");
    ok(Length == sizeof(EncryptedClientInfo) - 8, "Unexpected Client Info length %Iu\n", Length);
    ok(TermSrvRdpBcgrParseClientInfoPayload(Packet, Length, &ClientInfo) == TermSrvRdpBcgrSuccess,
       "Decrypted Client Info should parse\n");
    ok(ClientInfo.PayloadLength == sizeof(ClientInfoPlain) &&
       memcmp(ClientInfo.Payload, ClientInfoPlain, sizeof(ClientInfoPlain)) == 0,
       "Client Info decrypted to the wrong bytes\n");

    /* Unwrapping the same buffer again must not decrypt it a second time. */
    ok(TermSrvCryptUnwrapInbound(&Crypt, Packet, &Length), "Second unwrap failed\n");
    ok(TermSrvRdpBcgrParseClientInfoPayload(Packet, Length, &ClientInfo) == TermSrvRdpBcgrSuccess &&
       memcmp(ClientInfo.Payload, ClientInfoPlain, sizeof(ClientInfoPlain)) == 0,
       "A second unwrap changed the Client Info\n");

    /* A share PDU loses its security header and stays in step. */
    CopyMemory(Packet, EncryptedSynchronize, sizeof(EncryptedSynchronize));
    Length = sizeof(EncryptedSynchronize);
    ok(TermSrvCryptUnwrapInbound(&Crypt, Packet, &Length), "Synchronize unwrap failed\n");
    ok(Length == sizeof(EncryptedSynchronize) - 12, "Unexpected Synchronize length %Iu\n", Length);
    ok(memcmp(&Packet[14], SynchronizePlain, sizeof(SynchronizePlain)) == 0,
       "Synchronize decrypted to the wrong bytes\n");
    ok(TermSrvRdpBcgrParseShareDataPdu(Packet, Length, &ShareData) == TermSrvRdpBcgrSuccess &&
       ShareData.DataType == 0x1f,
       "Decrypted Synchronize should parse\n");
}

/* Confirm Active (MS-RDPBCGR 2.2.1.13.2): the General capability set's
 * extraFlags tell whether the client takes fast-path output. */
static VOID
TestConfirmActiveGeneralFlags(VOID)
{
    static const UCHAR ConfirmActive[] =
    {
        0x03, 0x00, 0x00, 0x42,
        0x02, 0xf0, 0x80,
        0x64, 0x00, 0x06, 0x03, 0xeb, 0x70, 0x34,
        /* share control header: totalLength 52, PDUTYPE_CONFIRMACTIVEPDU */
        0x34, 0x00, 0x13, 0x00, 0xef, 0x03,
        0xea, 0x03, 0x01, 0x00,             /* shareId */
        0xea, 0x03,                         /* originatorId */
        0x04, 0x00,                         /* lengthSourceDescriptor */
        0x24, 0x00,                         /* lengthCombinedCapabilities */
        0x4d, 0x53, 0x54, 0x53,             /* "MSTS" */
        0x02, 0x00, 0x00, 0x00,             /* numberCapabilities, pad */
        0x0d, 0x00, 0x04, 0x00,             /* an empty capability set first */
        0x01, 0x00, 0x18, 0x00,             /* CAPSTYPE_GENERAL, 24 bytes */
        0x01, 0x00, 0x03, 0x00, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x00, 0x1d, 0x04, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    USHORT Flags = 0xffff;

    ok(TermSrvRdpBcgrParseConfirmActiveGeneralFlags(ConfirmActive,
                                                    sizeof(ConfirmActive),
                                                    &Flags) == TermSrvRdpBcgrSuccess,
       "Confirm Active should parse\n");
    ok(Flags == 0x041d, "Unexpected General extraFlags 0x%x\n", Flags);

    ok(TermSrvRdpBcgrParseConfirmActiveGeneralFlags(ConfirmActive,
                                                    sizeof(ConfirmActive) - 8,
                                                    &Flags) != TermSrvRdpBcgrSuccess,
       "Truncated Confirm Active should fail\n");
}

START_TEST(RdpProtocol)
{
    TestSecurityExchangeWithLicenseFlag();
    TestShareDataUncompressedLength();
    TestInputEventArrays();
    TestStandardSecurityUnwrap();
    TestConfirmActiveGeneralFlags();
}
