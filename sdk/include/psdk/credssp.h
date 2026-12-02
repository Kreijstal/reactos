/*
 * PROJECT:     ReactOS SDK
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Credential Security Support Provider (CredSSP) definitions
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#ifndef _CREDSSP_H_
#define _CREDSSP_H_

#define CREDSSP_NAME        L"CREDSSP"
#define TS_SSP_NAME_A       "TSSSP"
#define TS_SSP_NAME         L"TSSSP"

#define szOID_TS_KP_TS_SERVER_AUTH  "1.3.6.1.4.1.311.54.1.2"

#define CREDSSP_SERVER_AUTH_NEGOTIATE       0x1
#define CREDSSP_SERVER_AUTH_CERTIFICATE     0x2
#define CREDSSP_SERVER_AUTH_LOOPBACK        0x4

#define CREDSSP_CRED_EX_VERSION             0
#define CREDSSP_FLAG_REDIRECT               0x1

typedef enum _CREDSSP_SUBMIT_TYPE
{
    CredsspPasswordCreds = 2,
    CredsspSchannelCreds = 4,
    CredsspCertificateCreds = 13,
    CredsspSubmitBufferBoth = 50,
    CredsspSubmitBufferBothOld = 51,
    CredsspCredEx = 100,
} CREDSPP_SUBMIT_TYPE;

typedef struct _CREDSSP_CRED
{
    CREDSPP_SUBMIT_TYPE Type;
    PVOID pSchannelCred;
    PVOID pSpnegoCred;
} CREDSSP_CRED, *PCREDSSP_CRED;

typedef struct _CREDSSP_CRED_EX
{
    CREDSPP_SUBMIT_TYPE Type;
    ULONG Version;
    ULONG Flags;
    ULONG Reserved;
    CREDSSP_CRED Cred;
} CREDSSP_CRED_EX, *PCREDSSP_CRED_EX;

#endif /* _CREDSSP_H_ */
