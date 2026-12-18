/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the server side of the Schannel security package
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <wincrypt.h>
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>

#define TEST_CONTAINER L"secur32_apitest_schannel_server"

typedef struct _PEER
{
    CredHandle Cred;
    CtxtHandle Ctxt;
    BOOL HaveCtxt;
    BOOL Done;
    /* What the other side sent and this side has not consumed yet */
    BYTE In[32768];
    ULONG InLength;
} PEER;

/* A self-signed RSA certificate whose (exportable) key is in TEST_CONTAINER */
static PCCERT_CONTEXT
CreateCertificate(VOID)
{
    CRYPT_KEY_PROV_INFO KeyProvInfo;
    CERT_NAME_BLOB Subject;
    PCCERT_CONTEXT Cert = NULL;
    HCRYPTPROV Prov;
    HCRYPTKEY Key;
    BYTE Name[256];

    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL, CRYPT_DELETEKEYSET);
    if (!CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL, CRYPT_NEWKEYSET))
    {
        skip("Cannot create a key container (%lu)\n", GetLastError());
        return NULL;
    }
    if (!CryptGenKey(Prov, AT_KEYEXCHANGE, (2048 << 16) | CRYPT_EXPORTABLE, &Key))
    {
        skip("Cannot create an RSA key (%lu)\n", GetLastError());
        CryptReleaseContext(Prov, 0);
        return NULL;
    }
    CryptDestroyKey(Key);

    Subject.pbData = Name;
    Subject.cbData = sizeof(Name);
    if (CertStrToNameW(X509_ASN_ENCODING, L"CN=localhost", CERT_X500_NAME_STR, NULL,
                       Name, &Subject.cbData, NULL))
    {
        ZeroMemory(&KeyProvInfo, sizeof(KeyProvInfo));
        KeyProvInfo.pwszContainerName = TEST_CONTAINER;
        KeyProvInfo.pwszProvName = MS_ENHANCED_PROV_W;
        KeyProvInfo.dwProvType = PROV_RSA_FULL;
        KeyProvInfo.dwKeySpec = AT_KEYEXCHANGE;
        Cert = CertCreateSelfSignCertificate(Prov, &Subject, 0, &KeyProvInfo, NULL, NULL, NULL, NULL);
    }
    ok(Cert != NULL, "CertCreateSelfSignCertificate failed (%lu)\n", GetLastError());
    CryptReleaseContext(Prov, 0);
    return Cert;
}

/* One step of either side: consume what the other side sent, append what
 * this side produces to the other's input. */
static SECURITY_STATUS
Step(
    _Inout_ PEER *Self,
    _Inout_ PEER *Other,
    _In_ BOOL Server)
{
    SecBuffer InBuffers[2], OutBuffer;
    SecBufferDesc InDesc, OutDesc;
    SECURITY_STATUS Status;
    BYTE Out[32768];
    ULONG Attributes;

    InBuffers[0].BufferType = SECBUFFER_TOKEN;
    InBuffers[0].pvBuffer = Self->In;
    InBuffers[0].cbBuffer = Self->InLength;
    InBuffers[1].BufferType = SECBUFFER_EMPTY;
    InBuffers[1].pvBuffer = NULL;
    InBuffers[1].cbBuffer = 0;
    InDesc.ulVersion = SECBUFFER_VERSION;
    InDesc.cBuffers = 2;
    InDesc.pBuffers = InBuffers;

    OutBuffer.BufferType = SECBUFFER_TOKEN;
    OutBuffer.pvBuffer = Out;
    OutBuffer.cbBuffer = sizeof(Out);
    OutDesc.ulVersion = SECBUFFER_VERSION;
    OutDesc.cBuffers = 1;
    OutDesc.pBuffers = &OutBuffer;

    if (Server)
    {
        Status = AcceptSecurityContext(&Self->Cred, Self->HaveCtxt ? &Self->Ctxt : NULL, &InDesc,
                                       ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM, 0,
                                       &Self->Ctxt, &OutDesc, &Attributes, NULL);
    }
    else
    {
        Status = InitializeSecurityContextW(&Self->Cred, Self->HaveCtxt ? &Self->Ctxt : NULL,
                                            (SEC_WCHAR *)L"localhost",
                                            ISC_REQ_CONFIDENTIALITY | ISC_REQ_STREAM |
                                            ISC_REQ_MANUAL_CRED_VALIDATION, 0, 0,
                                            Self->InLength ? &InDesc : NULL, 0,
                                            &Self->Ctxt, &OutDesc, &Attributes, NULL);
    }

    if (Status == SEC_E_INCOMPLETE_MESSAGE)
        return Status;
    if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
        return Status;

    Self->HaveCtxt = TRUE;
    if (Status == SEC_E_OK)
        Self->Done = TRUE;

    /* Keep what was not consumed */
    if (InBuffers[1].BufferType == SECBUFFER_EXTRA && InBuffers[1].cbBuffer <= Self->InLength)
    {
        MoveMemory(Self->In, Self->In + Self->InLength - InBuffers[1].cbBuffer, InBuffers[1].cbBuffer);
        Self->InLength = InBuffers[1].cbBuffer;
    }
    else
    {
        Self->InLength = 0;
    }

    if (OutBuffer.cbBuffer != 0 && OutBuffer.cbBuffer <= sizeof(Out) &&
        Other->InLength + OutBuffer.cbBuffer <= sizeof(Other->In))
    {
        CopyMemory(Other->In + Other->InLength, Out, OutBuffer.cbBuffer);
        Other->InLength += OutBuffer.cbBuffer;
    }
    return Status;
}

/* Sends Text from one side and checks that the other reads it back */
static VOID
Exchange(
    _In_ PEER *From,
    _In_ PEER *To,
    _In_z_ const char *Text)
{
    SecPkgContext_StreamSizes Sizes;
    SecBuffer Buffers[4];
    SecBufferDesc Desc;
    SECURITY_STATUS Status;
    BYTE Message[2048];
    ULONG Length = (ULONG)strlen(Text), i;

    Status = QueryContextAttributesW(&From->Ctxt, SECPKG_ATTR_STREAM_SIZES, &Sizes);
    ok(Status == SEC_E_OK, "SECPKG_ATTR_STREAM_SIZES returned 0x%lx\n", Status);
    if (Status != SEC_E_OK || Sizes.cbHeader + Length + Sizes.cbTrailer > sizeof(Message))
        return;

    CopyMemory(Message + Sizes.cbHeader, Text, Length);
    Buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
    Buffers[0].pvBuffer = Message;
    Buffers[0].cbBuffer = Sizes.cbHeader;
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Message + Sizes.cbHeader;
    Buffers[1].cbBuffer = Length;
    Buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
    Buffers[2].pvBuffer = Message + Sizes.cbHeader + Length;
    Buffers[2].cbBuffer = Sizes.cbTrailer;
    Buffers[3].BufferType = SECBUFFER_EMPTY;
    Buffers[3].pvBuffer = NULL;
    Buffers[3].cbBuffer = 0;
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 4;
    Desc.pBuffers = Buffers;
    Status = EncryptMessage(&From->Ctxt, 0, &Desc, 0);
    ok(Status == SEC_E_OK, "EncryptMessage returned 0x%lx\n", Status);
    if (Status != SEC_E_OK)
        return;
    Length = Buffers[0].cbBuffer + Buffers[1].cbBuffer + Buffers[2].cbBuffer;
    ok(memcmp(Message + Sizes.cbHeader, Text, strlen(Text)) != 0, "Plain text on the wire\n");

    for (i = 0; i < 4; i++)
    {
        Buffers[i].BufferType = SECBUFFER_EMPTY;
        Buffers[i].pvBuffer = NULL;
        Buffers[i].cbBuffer = 0;
    }
    Buffers[0].BufferType = SECBUFFER_DATA;
    Buffers[0].pvBuffer = Message;
    Buffers[0].cbBuffer = Length;
    Status = DecryptMessage(&To->Ctxt, &Desc, 0, NULL);
    ok(Status == SEC_E_OK, "DecryptMessage returned 0x%lx\n", Status);
    for (i = 0; Status == SEC_E_OK && i < 4; i++)
    {
        if (Buffers[i].BufferType == SECBUFFER_DATA)
        {
            ok(Buffers[i].cbBuffer == strlen(Text) &&
               memcmp(Buffers[i].pvBuffer, Text, strlen(Text)) == 0,
               "Received %lu bytes, not '%s'\n", Buffers[i].cbBuffer, Text);
            return;
        }
    }
    ok(Status != SEC_E_OK, "No SECBUFFER_DATA after DecryptMessage\n");
}

static VOID
TestLoopback(VOID)
{
    static PEER Client, Server;
    SCHANNEL_CRED ServerCred, ClientCred;
    SECURITY_STATUS Status, ClientStatus;
    PCCERT_CONTEXT Cert;
    TimeStamp Expiry;
    SecPkgContext_StreamSizes Sizes;
    ULONG Round;
    HCRYPTPROV Prov;

    Cert = CreateCertificate();
    if (Cert == NULL)
        return;

    ZeroMemory(&Client, sizeof(Client));
    ZeroMemory(&Server, sizeof(Server));

    /* Inbound credentials need a certificate with a private key */
    ZeroMemory(&ServerCred, sizeof(ServerCred));
    ServerCred.dwVersion = SCHANNEL_CRED_VERSION;
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)UNISP_NAME_W, SECPKG_CRED_INBOUND, NULL,
                                       &ServerCred, NULL, NULL, &Server.Cred, &Expiry);
    ok(Status == SEC_E_NO_CREDENTIALS, "Inbound credentials without a certificate: 0x%lx\n", Status);
    if (Status == SEC_E_OK)
        FreeCredentialsHandle(&Server.Cred);

    ServerCred.cCreds = 1;
    ServerCred.paCred = &Cert;
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)UNISP_NAME_W, SECPKG_CRED_INBOUND, NULL,
                                       &ServerCred, NULL, NULL, &Server.Cred, &Expiry);
    ok(Status == SEC_E_OK, "Inbound credentials: 0x%lx\n", Status);
    if (Status != SEC_E_OK)
        goto Done;

    ZeroMemory(&ClientCred, sizeof(ClientCred));
    ClientCred.dwVersion = SCHANNEL_CRED_VERSION;
    ClientCred.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL,
                                       &ClientCred, NULL, NULL, &Client.Cred, &Expiry);
    ok(Status == SEC_E_OK, "Outbound credentials: 0x%lx\n", Status);
    if (Status != SEC_E_OK)
    {
        FreeCredentialsHandle(&Server.Cred);
        goto Done;
    }

    /* A truncated ClientHello is not enough to answer */
    ClientStatus = Step(&Client, &Server, FALSE);
    ok(ClientStatus == SEC_I_CONTINUE_NEEDED, "First client step returned 0x%lx\n", ClientStatus);
    ok(Server.InLength > 10, "ClientHello of %lu bytes\n", Server.InLength);
    if (Server.InLength > 10)
    {
        ULONG Full = Server.InLength;

        Server.InLength = 4;
        Status = Step(&Server, &Client, TRUE);
        ok(Status == SEC_E_INCOMPLETE_MESSAGE, "Truncated ClientHello: 0x%lx\n", Status);
        ok(!Server.HaveCtxt, "Context created for a truncated ClientHello\n");
        Server.InLength = Full;
    }

    for (Round = 0; Round < 8 && !(Client.Done && Server.Done); Round++)
    {
        if (!Server.Done && Server.InLength != 0)
        {
            Status = Step(&Server, &Client, TRUE);
            ok(Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED,
               "AcceptSecurityContext round %lu returned 0x%lx\n", Round, Status);
            if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
                break;
        }
        if (!Client.Done && Client.InLength != 0)
        {
            Status = Step(&Client, &Server, FALSE);
            ok(Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED,
               "InitializeSecurityContext round %lu returned 0x%lx\n", Round, Status);
            if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
                break;
        }
    }
    ok(Server.Done, "Server handshake did not complete\n");
    ok(Client.Done, "Client handshake did not complete\n");
    ok(Server.InLength == 0 && Client.InLength == 0, "Left over %lu/%lu bytes\n",
       Server.InLength, Client.InLength);

    if (Server.Done && Client.Done)
    {
        Status = QueryContextAttributesW(&Server.Ctxt, SECPKG_ATTR_STREAM_SIZES, &Sizes);
        ok(Status == SEC_E_OK, "Server SECPKG_ATTR_STREAM_SIZES returned 0x%lx\n", Status);
        ok(Status != SEC_E_OK || (Sizes.cbHeader >= 5 && Sizes.cbMaximumMessage >= 16384),
           "Stream sizes %lu/%lu/%lu\n", Sizes.cbHeader, Sizes.cbTrailer, Sizes.cbMaximumMessage);

        Exchange(&Client, &Server, "Hello from the client");
        Exchange(&Server, &Client, "Hello from the server");
    }

    if (Server.HaveCtxt)
        DeleteSecurityContext(&Server.Ctxt);
    if (Client.HaveCtxt)
        DeleteSecurityContext(&Client.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    FreeCredentialsHandle(&Server.Cred);

Done:
    CertFreeCertificateContext(Cert);
    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL, CRYPT_DELETEKEYSET);
}

START_TEST(SchannelServer)
{
    TestLoopback();
}
