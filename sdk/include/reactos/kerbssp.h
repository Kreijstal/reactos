/*
 * PROJECT:     ReactOS Kerberos security package
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Private LsaCallAuthenticationPackage messages through which
 *              the secur32 Kerberos SSP drives the SpXxx functions of
 *              kerberos.dll inside lsass
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#pragma once

/*
 * Windows runs SpInitLsaModeContext and friends in lsass through its own
 * SSPI LPC interface; ReactOS' lsasrv only dispatches LsaApCallPackage, so
 * the user-mode half of the package marshals each SSPI call into one of
 * these messages. Every request and reply is position independent (offsets
 * from the start of the message, 64-bit handles), so 32-bit clients talk to
 * a 64-bit lsass unchanged.
 *
 * The message type values are outside KERB_PROTOCOL_MESSAGE_TYPE.
 */

#define KERB_SSP_MESSAGE_BASE           0x4B535000

typedef enum _KERB_SSP_MESSAGE_TYPE
{
    KerbSspAcquireCredentials = KERB_SSP_MESSAGE_BASE + 1,
    KerbSspFreeCredentials,
    KerbSspInitializeContext,
    KerbSspAcceptContext,
    KerbSspDeleteContext,
    KerbSspQueryContextAttributes,
    KerbSspMakeSignature,
    KerbSspVerifySignature,
    KerbSspSealMessage,
    KerbSspUnsealMessage,
} KERB_SSP_MESSAGE_TYPE;

#define KERB_SSP_MAX_BUFFERS            8
#define KERB_SSP_MAX_MESSAGE            (256 * 1024)

/* A SecBuffer; its bytes are at Offset in the message. In a reply, a buffer
 * flagged KERB_SSP_BUFFER_IN_STREAM has no bytes of its own: it points
 * StreamOffset bytes into the caller's SECBUFFER_STREAM buffer. */
#define KERB_SSP_BUFFER_IN_STREAM       0x00000001

typedef struct _KERB_SSP_BUFFER
{
    ULONG BufferType;
    ULONG Offset;
    ULONG Length;
    ULONG Flags;
    ULONG StreamOffset;
} KERB_SSP_BUFFER, *PKERB_SSP_BUFFER;

/* UTF-16 string at Offset, Length in bytes */
typedef struct _KERB_SSP_STRING
{
    ULONG Offset;
    ULONG Length;
} KERB_SSP_STRING, *PKERB_SSP_STRING;

typedef struct _KERB_SSP_REQUEST
{
    ULONG MessageType;          /* KERB_SSP_MESSAGE_TYPE */
    ULONG Flags;                /* fCredentialUse, fContextReq or QOP */
    ULONGLONG Credential;
    ULONGLONG Context;
    ULONG SequenceNumber;
    ULONG Attribute;            /* SECPKG_ATTR_* */
    KERB_SSP_STRING Target;     /* principal or target name */
    ULONG HaveIdentity;
    KERB_SSP_STRING User;
    KERB_SSP_STRING Domain;
    KERB_SSP_STRING Password;
    ULONG BufferCount;
    KERB_SSP_BUFFER Buffers[KERB_SSP_MAX_BUFFERS];
} KERB_SSP_REQUEST, *PKERB_SSP_REQUEST;

typedef struct _KERB_SSP_RESPONSE
{
    ULONG MessageType;
    LONG Status;                /* SECURITY_STATUS */
    ULONGLONG Credential;
    ULONGLONG Context;
    LONGLONG Expiry;
    ULONG ContextAttributes;
    ULONG Qop;
    KERB_SSP_BUFFER Data;       /* attribute data */
    ULONG BufferCount;
    KERB_SSP_BUFFER Buffers[KERB_SSP_MAX_BUFFERS];
} KERB_SSP_RESPONSE, *PKERB_SSP_RESPONSE;
