/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the server side of CredSSP (AcceptSecurityContext)
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <wincrypt.h>
#include <lm.h>
#define SECURITY_WIN32
#include <security.h>
#include <schannel.h>
#include <credssp.h>
#include <reactos/credsspsrv.h>

#define TEST_CONTAINER L"secur32_apitest_credssp_server"
#define TEST_USER L"csspsrvtest"
#define TEST_PASSWORD L"Cssp-Srv-42!"

typedef struct _PEER
{
    CredHandle Cred;
    CtxtHandle Ctxt;
    BOOL HaveCtxt;
    BOOL Server;
    SECURITY_STATUS Status;
    BYTE In[65536];
    ULONG InLength;
} PEER;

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
    if (!CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL, CRYPT_NEWKEYSET) ||
        !CryptGenKey(Prov, AT_KEYEXCHANGE, (2048 << 16) | CRYPT_EXPORTABLE, &Key))
    {
        skip("Cannot create an RSA key (%lu)\n", GetLastError());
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

/* One call on one side: it consumes its input (keeping the EXTRA part) and
 * appends what it produces to the other side's input */
static VOID
Step(PEER *Self, PEER *Other)
{
    SecBuffer InBuffers[2], OutBuffer;
    SecBufferDesc InDesc, OutDesc;
    BYTE Out[32768];
    ULONG Attributes;

    InBuffers[0].BufferType = SECBUFFER_TOKEN;
    InBuffers[0].pvBuffer = Self->In;
    InBuffers[0].cbBuffer = Self->InLength;
    InBuffers[1].BufferType = SECBUFFER_EMPTY;
    InBuffers[1].pvBuffer = NULL;
    InBuffers[1].cbBuffer = 0;
    InDesc.ulVersion = OutDesc.ulVersion = SECBUFFER_VERSION;
    InDesc.cBuffers = 2;
    InDesc.pBuffers = InBuffers;
    OutBuffer.BufferType = SECBUFFER_TOKEN;
    OutBuffer.pvBuffer = Out;
    OutBuffer.cbBuffer = sizeof(Out);
    OutDesc.cBuffers = 1;
    OutDesc.pBuffers = &OutBuffer;

    if (Self->Server)
    {
        Self->Status = AcceptSecurityContext(&Self->Cred, Self->HaveCtxt ? &Self->Ctxt : NULL, &InDesc,
                                             ASC_REQ_CONFIDENTIALITY | ASC_REQ_STREAM |
                                             ASC_REQ_EXTENDED_ERROR, 0, &Self->Ctxt, &OutDesc,
                                             &Attributes, NULL);
    }
    else
    {
        Self->Status = InitializeSecurityContextW(&Self->Cred, Self->HaveCtxt ? &Self->Ctxt : NULL,
                                                  (SEC_WCHAR *)L"TERMSRV/localhost",
                                                  ISC_REQ_CONFIDENTIALITY | ISC_REQ_STREAM, 0, 0,
                                                  Self->HaveCtxt ? &InDesc : NULL, 0, &Self->Ctxt,
                                                  &OutDesc, &Attributes, NULL);
    }
    if (Self->Status == SEC_E_INCOMPLETE_MESSAGE)
    {
        OutBuffer.cbBuffer = 0;
    }
    else
    {
        if (Self->Status == SEC_E_OK || Self->Status == SEC_I_CONTINUE_NEEDED)
            Self->HaveCtxt = TRUE;
        if (InBuffers[1].BufferType == SECBUFFER_EXTRA)
        {
            MoveMemory(Self->In, Self->In + Self->InLength - InBuffers[1].cbBuffer, InBuffers[1].cbBuffer);
            Self->InLength = InBuffers[1].cbBuffer;
        }
        else
        {
            Self->InLength = 0;
        }
    }
    if (OutBuffer.cbBuffer && Other->InLength + OutBuffer.cbBuffer <= sizeof(Other->In))
    {
        memcpy(Other->In + Other->InLength, Out, OutBuffer.cbBuffer);
        Other->InLength += OutBuffer.cbBuffer;
    }
}

/* Runs both sides until neither has anything to do; the server's result */
static SECURITY_STATUS
Run(PCCERT_CONTEXT Cert, PCWSTR Password, PEER *Client, PEER *Server)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    SCHANNEL_CRED ClientTls, ServerTls;
    CREDSSP_CRED ClientCred, ServerCred;
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD ComputerLength = ARRAYSIZE(Computer);
    ULONG Round;

    ZeroMemory(Client, sizeof(*Client));
    ZeroMemory(Server, sizeof(*Server));
    Server->Server = TRUE;
    Client->Status = Server->Status = SEC_I_CONTINUE_NEEDED;

    GetComputerNameW(Computer, &ComputerLength);
    ZeroMemory(&Identity, sizeof(Identity));
    Identity.User = (USHORT *)TEST_USER;
    Identity.UserLength = (ULONG)wcslen(TEST_USER);
    Identity.Domain = (USHORT *)Computer;
    Identity.DomainLength = ComputerLength;
    Identity.Password = (USHORT *)Password;
    Identity.PasswordLength = (ULONG)wcslen(Password);
    Identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    ZeroMemory(&ClientTls, sizeof(ClientTls));
    ClientTls.dwVersion = SCHANNEL_CRED_VERSION;
    ClientTls.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION;
    ClientCred.Type = CredsspSubmitBufferBoth;
    ClientCred.pSchannelCred = &ClientTls;
    ClientCred.pSpnegoCred = &Identity;
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)CREDSSP_NAME, SECPKG_CRED_OUTBOUND, NULL, &ClientCred,
                                 NULL, NULL, &Client->Cred, NULL) == SEC_E_OK, "No client credentials\n");

    ZeroMemory(&ServerTls, sizeof(ServerTls));
    ServerTls.dwVersion = SCHANNEL_CRED_VERSION;
    ServerTls.cCreds = 1;
    ServerTls.paCred = &Cert;
    ServerCred.Type = CredsspSchannelCreds;
    ServerCred.pSchannelCred = &ServerTls;
    ServerCred.pSpnegoCred = NULL;
    Server->Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)CREDSSP_NAME, SECPKG_CRED_INBOUND, NULL,
                                               &ServerCred, NULL, NULL, &Server->Cred, NULL);
    ok(Server->Status == SEC_E_OK, "No server credentials (0x%lx)\n", Server->Status);
    if (Server->Status != SEC_E_OK)
        return Server->Status;
    Server->Status = SEC_I_CONTINUE_NEEDED;

    Step(Client, Server);
    for (Round = 0; Round < 20; Round++)
    {
        BOOL ServerWorks = Server->InLength && (Server->Status == SEC_I_CONTINUE_NEEDED ||
                                                Server->Status == SEC_E_INCOMPLETE_MESSAGE);
        BOOL ClientWorks = Client->InLength && (Client->Status == SEC_I_CONTINUE_NEEDED ||
                                                Client->Status == SEC_E_INCOMPLETE_MESSAGE);
        if (ServerWorks)
            Step(Server, Client);
        if (ClientWorks)
            Step(Client, Server);
        if (!ServerWorks && !ClientWorks)
            break;
    }
    return Server->Status;
}

static VOID
Cleanup(PEER *Client, PEER *Server)
{
    if (Client->HaveCtxt)
        DeleteSecurityContext(&Client->Ctxt);
    if (Server->HaveCtxt)
        DeleteSecurityContext(&Server->Ctxt);
    FreeCredentialsHandle(&Client->Cred);
    FreeCredentialsHandle(&Server->Cred);
}

/* Application data after the handshake, as RDP sends it */
static VOID
TestStream(PEER *From, PEER *To)
{
    SecPkgContext_StreamSizes Sizes;
    SecBuffer Buffers[4];
    SecBufferDesc Desc;
    BYTE Record[256];
    static const char Text[] = "MCS Connect Initial";
    ULONG i;

    ok(QueryContextAttributesW(&From->Ctxt, SECPKG_ATTR_STREAM_SIZES, &Sizes) == SEC_E_OK, "No sizes\n");
    memcpy(Record + Sizes.cbHeader, Text, sizeof(Text));
    Buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
    Buffers[0].pvBuffer = Record;
    Buffers[0].cbBuffer = Sizes.cbHeader;
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Record + Sizes.cbHeader;
    Buffers[1].cbBuffer = sizeof(Text);
    Buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
    Buffers[2].pvBuffer = Record + Sizes.cbHeader + sizeof(Text);
    Buffers[2].cbBuffer = Sizes.cbTrailer;
    Buffers[3].BufferType = SECBUFFER_EMPTY;
    Buffers[3].cbBuffer = 0;
    Buffers[3].pvBuffer = NULL;
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 4;
    Desc.pBuffers = Buffers;
    ok(EncryptMessage(&From->Ctxt, 0, &Desc, 0) == SEC_E_OK, "EncryptMessage failed\n");

    Buffers[0].BufferType = SECBUFFER_DATA;
    Buffers[0].pvBuffer = Record;
    Buffers[0].cbBuffer = Sizes.cbHeader + sizeof(Text) + Buffers[2].cbBuffer;
    for (i = 1; i < 4; i++)
    {
        Buffers[i].BufferType = SECBUFFER_EMPTY;
        Buffers[i].cbBuffer = 0;
        Buffers[i].pvBuffer = NULL;
    }
    ok(DecryptMessage(&To->Ctxt, &Desc, 0, NULL) == SEC_E_OK, "DecryptMessage failed\n");
    ok(Buffers[1].BufferType == SECBUFFER_DATA && Buffers[1].cbBuffer == sizeof(Text) &&
       !memcmp(Buffers[1].pvBuffer, Text, sizeof(Text)), "Wrong data\n");
}

START_TEST(CredSspServer)
{
    static PEER Client, Server;
    PCCERT_CONTEXT Cert;
    PCSSP_CREDENTIALS Credentials;
    SECURITY_STATUS Status;
    USER_INFO_1 Info;
    HANDLE Token;
    HCRYPTPROV Prov;

    NetUserDel(NULL, TEST_USER);
    ZeroMemory(&Info, sizeof(Info));
    Info.usri1_name = TEST_USER;
    Info.usri1_password = TEST_PASSWORD;
    Info.usri1_priv = USER_PRIV_USER;
    Info.usri1_flags = UF_SCRIPT | UF_DONT_EXPIRE_PASSWD;
    if (NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL) != NERR_Success)
    {
        skip("Cannot make the test account\n");
        return;
    }
    Cert = CreateCertificate();
    if (Cert == NULL)
        goto Quit;

    /* The right password: both sides done, the credentials delegated */
    Status = Run(Cert, TEST_PASSWORD, &Client, &Server);
    ok(Status == SEC_E_OK, "Server returned 0x%lx\n", Status);
    ok(Client.Status == SEC_E_OK, "Client returned 0x%lx\n", Client.Status);
    if (Status == SEC_E_OK && Client.Status == SEC_E_OK)
    {
        Credentials = NULL;
        ok(QueryContextAttributesW(&Server.Ctxt, SECPKG_ATTR_REACTOS_CREDSSP_CREDENTIALS, &Credentials) == SEC_E_OK,
           "No delegated credentials\n");
        if (Credentials != NULL)
        {
            ok(Credentials->UserLength == wcslen(TEST_USER) && !wcscmp(Credentials->User, TEST_USER),
               "User '%S'\n", Credentials->User);
            ok(Credentials->PasswordLength == wcslen(TEST_PASSWORD) && !wcscmp(Credentials->Password, TEST_PASSWORD),
               "Wrong password\n");
            ok(Credentials->DomainLength > 0, "No domain\n");
            FreeContextBuffer(Credentials);
        }
        Token = NULL;
        ok(QuerySecurityContextToken(&Server.Ctxt, &Token) == SEC_E_OK && Token != NULL, "No token\n");
        if (Token != NULL)
            CloseHandle(Token);
        TestStream(&Client, &Server);
        TestStream(&Server, &Client);
    }
    Cleanup(&Client, &Server);

    /* A wrong password: refused, and the client is told why */
    Status = Run(Cert, L"wrong", &Client, &Server);
    ok(Status == SEC_E_LOGON_DENIED, "Server returned 0x%lx\n", Status);
    ok(Client.Status == SEC_E_LOGON_DENIED, "Client returned 0x%lx\n", Client.Status);
    Cleanup(&Client, &Server);

    CertFreeCertificateContext(Cert);
    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL, CRYPT_DELETEKEYSET);
Quit:
    NetUserDel(NULL, TEST_USER);
}
