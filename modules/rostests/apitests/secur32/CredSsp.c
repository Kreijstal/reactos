/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the CredSSP security package
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#define SECURITY_WIN32
#include <security.h>
#include <credssp.h>

#define CREDSSP_CAPS_WIN81  0x00810733

static void test_package_info(void)
{
    PSecPkgInfoW info = NULL, list = NULL;
    SECURITY_STATUS status;
    ULONG count = 0, i;
    BOOL found = FALSE;

    status = QuerySecurityPackageInfoW((SEC_WCHAR *)CREDSSP_NAME, &info);
    ok(status == SEC_E_OK, "QuerySecurityPackageInfoW returned 0x%lx\n", status);
    if (status == SEC_E_OK)
    {
        ok(!wcscmp(info->Name, L"CREDSSP"), "Name %S\n", info->Name);
        ok(info->wVersion == 1, "wVersion %u\n", info->wVersion);
        ok(info->wRPCID == 0xFFFF, "wRPCID %u\n", info->wRPCID);
        ok((info->fCapabilities & (SECPKG_FLAG_INTEGRITY | SECPKG_FLAG_PRIVACY |
                                   SECPKG_FLAG_CONNECTION | SECPKG_FLAG_STREAM)) ==
           (SECPKG_FLAG_INTEGRITY | SECPKG_FLAG_PRIVACY | SECPKG_FLAG_CONNECTION | SECPKG_FLAG_STREAM),
           "fCapabilities 0x%08lx\n", info->fCapabilities);
        if (GetNTVersion() == _WIN32_WINNT_WINBLUE)
            ok(info->fCapabilities == CREDSSP_CAPS_WIN81, "fCapabilities 0x%08lx\n", info->fCapabilities);
        else
            ok(info->fCapabilities != 0, "fCapabilities 0x%08lx\n", info->fCapabilities);
        ok(info->cbMaxToken >= 16384, "cbMaxToken %lu\n", info->cbMaxToken);
        FreeContextBuffer(info);
    }

    status = EnumerateSecurityPackagesW(&count, &list);
    ok(status == SEC_E_OK, "EnumerateSecurityPackagesW returned 0x%lx\n", status);
    for (i = 0; status == SEC_E_OK && i < count; i++)
    {
        if (!wcscmp(list[i].Name, L"CREDSSP"))
            found = TRUE;
    }
    ok(found, "CREDSSP is not enumerated\n");
    if (list)
        FreeContextBuffer(list);
}

static void test_credentials(void)
{
    SEC_WINNT_AUTH_IDENTITY_W id;
    CREDSSP_CRED cred_data;
    CredHandle cred;
    TimeStamp expiry;
    SECURITY_STATUS status;

    id.User = (unsigned short *)L"User";
    id.UserLength = 4;
    id.Domain = (unsigned short *)L"Domain";
    id.DomainLength = 6;
    id.Password = (unsigned short *)L"Password";
    id.PasswordLength = 8;
    id.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    /* An identity structure is not what CredsspPasswordCreds carries */
    cred_data.Type = CredsspPasswordCreds;
    cred_data.pSchannelCred = NULL;
    cred_data.pSpnegoCred = &id;
    status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)CREDSSP_NAME, SECPKG_CRED_OUTBOUND, NULL,
                                       &cred_data, NULL, NULL, &cred, &expiry);
    ok(status != SEC_E_OK, "CredsspPasswordCreds: 0x%lx\n", status);
    if (status == SEC_E_OK)
        FreeCredentialsHandle(&cred);

    /* Both halves of CredsspSubmitBufferBoth are optional */
    cred_data.Type = CredsspSubmitBufferBoth;
    cred_data.pSchannelCred = NULL;
    cred_data.pSpnegoCred = NULL;
    status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)CREDSSP_NAME, SECPKG_CRED_OUTBOUND, NULL,
                                       &cred_data, NULL, NULL, &cred, &expiry);
    ok(status == SEC_E_OK, "CredsspSubmitBufferBoth without credentials: 0x%lx\n", status);
    if (status == SEC_E_OK)
        FreeCredentialsHandle(&cred);
}

/* The first token of a client context is the TLS ClientHello */
static void test_first_token(void)
{
    SEC_WINNT_AUTH_IDENTITY_W id;
    CREDSSP_CRED cred_data;
    CredHandle cred;
    CtxtHandle ctx;
    TimeStamp expiry;
    SECURITY_STATUS status;
    SecBuffer out_buf = { 0, SECBUFFER_TOKEN, NULL };
    SecBufferDesc out_desc = { SECBUFFER_VERSION, 1, &out_buf };
    ULONG attrs = 0;
    const BYTE *p;

    id.User = (unsigned short *)L"User";
    id.UserLength = 4;
    id.Domain = (unsigned short *)L"Domain";
    id.DomainLength = 6;
    id.Password = (unsigned short *)L"Password";
    id.PasswordLength = 8;
    id.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    cred_data.Type = CredsspSubmitBufferBoth;
    cred_data.pSchannelCred = NULL;
    cred_data.pSpnegoCred = &id;

    status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)CREDSSP_NAME, SECPKG_CRED_OUTBOUND, NULL,
                                       &cred_data, NULL, NULL, &cred, &expiry);
    ok(status == SEC_E_OK, "AcquireCredentialsHandleW returned 0x%lx\n", status);
    if (status != SEC_E_OK)
        return;

    status = InitializeSecurityContextW(&cred, NULL, (SEC_WCHAR *)L"TERMSRV/server.example",
                                        ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_CONFIDENTIALITY |
                                        ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT |
                                        ISC_REQ_MANUAL_CRED_VALIDATION,
                                        0, 0, NULL, 0, &ctx, &out_desc, &attrs, &expiry);
    ok(status == SEC_I_CONTINUE_NEEDED, "InitializeSecurityContextW returned 0x%lx\n", status);
    if (status == SEC_I_CONTINUE_NEEDED)
    {
        /* What Schannel grants */
        ok((attrs & (ISC_RET_CONFIDENTIALITY | ISC_RET_SEQUENCE_DETECT | ISC_RET_REPLAY_DETECT |
                     ISC_RET_STREAM | ISC_RET_ALLOCATED_MEMORY)) ==
           (ISC_RET_CONFIDENTIALITY | ISC_RET_SEQUENCE_DETECT | ISC_RET_REPLAY_DETECT |
            ISC_RET_STREAM | ISC_RET_ALLOCATED_MEMORY), "attributes 0x%lx\n", attrs);
        ok(out_buf.cbBuffer > 5 && out_buf.pvBuffer != NULL, "token of %lu bytes\n", out_buf.cbBuffer);
        if (out_buf.cbBuffer > 5 && out_buf.pvBuffer)
        {
            p = out_buf.pvBuffer;
            /* TLS record: handshake (22), version 3.x, ClientHello (1) */
            ok(p[0] == 22, "record type %u\n", p[0]);
            ok(p[1] == 3, "record version %u.%u\n", p[1], p[2]);
            ok(p[5] == 1, "handshake type %u\n", p[5]);
        }
        FreeContextBuffer(out_buf.pvBuffer);
        DeleteSecurityContext(&ctx);
    }

    FreeCredentialsHandle(&cred);
}

START_TEST(CredSsp)
{
    test_package_info();
    test_credentials();
    test_first_token();
}
