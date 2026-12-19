/*
 * PROJECT:     ReactOS Terminal Services
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     TLS security layer (Enhanced RDP Security) through Schannel
 */

#pragma once

#include <winsock2.h>
#include <windows.h>
#include <wincrypt.h>
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <credssp.h>
#include <reactos/credsspsrv.h>

/* Like Windows: the self-signed certificate lives in the local machine's
 * "Remote Desktop" store, its key in the TSSecKeySet1 machine container, and
 * WinStations\RDP-Tcp\SSLCertificateSHA1Hash names a certificate of the
 * local machine's "My" store to use instead. */
#define TERMSRV_TLS_STORE_NAME L"Remote Desktop"
#define TERMSRV_TLS_KEY_CONTAINER L"TSSecKeySet1"
#define TERMSRV_TLS_CERT_HASH_VALUE L"SSLCertificateSHA1Hash"

/* Self-signed certificates are good for six months, then made again */
#define TERMSRV_TLS_CERT_VALIDITY_DAYS 180

/* A TLS record holds at most 16 KB of data, plus header and trailer */
#define TERMSRV_TLS_RECORD_BUFFER (16384 + 2048)

typedef struct _TERMSRV_TLS
{
    CredHandle Credentials;
    CtxtHandle Context;
    BOOL HaveCredentials;
    BOOL HaveContext;
    BOOL Established;
    SecPkgContext_StreamSizes Sizes;
    /* Received from the socket, not decrypted yet */
    UCHAR Incoming[2 * TERMSRV_TLS_RECORD_BUFFER];
    SIZE_T IncomingLength;
    /* Decrypted, not read yet */
    UCHAR Plain[TERMSRV_TLS_RECORD_BUFFER];
    SIZE_T PlainOffset;
    SIZE_T PlainLength;
} TERMSRV_TLS;

/* Makes a self-signed server authentication certificate for SubjectName
 * (a common name) with a new exportable 2048-bit RSA key exchange key in
 * the given key container (KeySetFlags: 0 or CRYPT_MACHINE_KEYSET), valid
 * from an hour ago for ValidityDays. NULL on failure. */
PCCERT_CONTEXT
TermSrvTlsCreateCertificate(
    _In_z_ PCWSTR SubjectName,
    _In_z_ PCWSTR Container,
    _In_ DWORD KeySetFlags,
    _In_ DWORD ValidityDays);

/* A certificate of the store, issued to SubjectName, valid now and with a
 * usable private key; NULL if there is none. */
PCCERT_CONTEXT
TermSrvTlsFindCertificate(
    _In_ HCERTSTORE Store,
    _In_z_ PCWSTR SubjectName);

/* The certificate the listener presents: the one SSLCertificateSHA1Hash
 * names, else the computer's self-signed one, made (and stored) on first
 * use. NULL if no certificate can be had. */
PCCERT_CONTEXT
TermSrvTlsGetServerCertificate(
    _In_opt_ HKEY WinStationKey);

/* Runs the server side of the TLS handshake on Socket (non-blocking), for at
 * most TimeoutMs or until StopEvent is set; with CredSsp, the CredSSP
 * exchange (Network Level Authentication) inside it as well. Bytes the
 * client sent after the handshake stay buffered for TermSrvTlsReceive. */
BOOL
TermSrvTlsAccept(
    _Out_ TERMSRV_TLS *Tls,
    _In_ PCCERT_CONTEXT Certificate,
    _In_ BOOL CredSsp,
    _In_ SOCKET Socket,
    _In_opt_ HANDLE StopEvent,
    _In_ DWORD TimeoutMs);

/* After a CredSSP handshake: the credentials the client delegated. Free with
 * TermSrvTlsFreeCredentials. */
PCSSP_CREDENTIALS
TermSrvTlsGetCredentials(
    _In_ TERMSRV_TLS *Tls);

VOID
TermSrvTlsFreeCredentials(
    _In_ PCSSP_CREDENTIALS Credentials);

/* recv() on the TLS stream: decrypted bytes, 0 when the client closed the
 * connection, SOCKET_ERROR (WSAEWOULDBLOCK: nothing to read yet). */
INT
TermSrvTlsReceive(
    _Inout_ TERMSRV_TLS *Tls,
    _In_ SOCKET Socket,
    _Out_writes_bytes_to_(Length, return) UCHAR *Buffer,
    _In_ INT Length);

/* TRUE when TermSrvTlsReceive can return data without reading the socket */
BOOL
TermSrvTlsPending(
    _In_ const TERMSRV_TLS *Tls);

/* Encrypts and sends all of Buffer */
BOOL
TermSrvTlsSend(
    _Inout_ TERMSRV_TLS *Tls,
    _In_ SOCKET Socket,
    _In_reads_bytes_(Length) const UCHAR *Buffer,
    _In_ SIZE_T Length);

VOID
TermSrvTlsClose(
    _Inout_ TERMSRV_TLS *Tls);
