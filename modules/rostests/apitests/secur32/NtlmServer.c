/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the NTLM server side of AcceptSecurityContext
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <lm.h>
#define SECURITY_WIN32
#include <security.h>

/* A local account the test makes and removes, with a password it knows */
#define TEST_USER L"ntlmsrvtest"
#define TEST_PASSWORD L"Ntlm-Srv-42!"

static BOOL
MakeAccount(VOID)
{
    USER_INFO_1 Info;
    NET_API_STATUS Status;

    NetUserDel(NULL, TEST_USER);
    ZeroMemory(&Info, sizeof(Info));
    Info.usri1_name = TEST_USER;
    Info.usri1_password = TEST_PASSWORD;
    Info.usri1_priv = USER_PRIV_USER;
    Info.usri1_flags = UF_SCRIPT | UF_DONT_EXPIRE_PASSWD;
    Status = NetUserAdd(NULL, 1, (LPBYTE)&Info, NULL);
    if (Status != NERR_Success)
    {
        skip("Cannot make the test account (%lu)\n", Status);
        return FALSE;
    }
    return TRUE;
}

/* One exchange of client and server tokens; the result of the server */
static SECURITY_STATUS
Handshake(PCWSTR Password, PCtxtHandle Client, PCtxtHandle Server,
          PCredHandle ClientCred, PCredHandle ServerCred, ULONG *ServerAttributes)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    SecBuffer InBuffer, OutBuffer;
    SecBufferDesc InDesc, OutDesc;
    BYTE In[4096], Out[4096];
    SECURITY_STATUS ClientStatus, ServerStatus = SEC_E_INTERNAL_ERROR;
    ULONG Attributes, Round;
    TimeStamp Expiry;
    BOOL HaveClient = FALSE, HaveServer = FALSE;
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD ComputerLength = ARRAYSIZE(Computer);

    GetComputerNameW(Computer, &ComputerLength);
    ZeroMemory(&Identity, sizeof(Identity));
    Identity.User = (USHORT *)TEST_USER;
    Identity.UserLength = (ULONG)wcslen(TEST_USER);
    Identity.Domain = (USHORT *)Computer;
    Identity.DomainLength = ComputerLength;
    Identity.Password = (USHORT *)Password;
    Identity.PasswordLength = (ULONG)wcslen(Password);
    Identity.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;

    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"NTLM", SECPKG_CRED_OUTBOUND, NULL, &Identity,
                                 NULL, NULL, ClientCred, &Expiry) == SEC_E_OK, "No client credentials\n");
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"NTLM", SECPKG_CRED_INBOUND, NULL, NULL,
                                 NULL, NULL, ServerCred, &Expiry) == SEC_E_OK, "No server credentials\n");

    InDesc.ulVersion = OutDesc.ulVersion = SECBUFFER_VERSION;
    InDesc.cBuffers = OutDesc.cBuffers = 1;
    InDesc.pBuffers = &InBuffer;
    OutDesc.pBuffers = &OutBuffer;
    InBuffer.BufferType = OutBuffer.BufferType = SECBUFFER_TOKEN;
    InBuffer.cbBuffer = 0;

    for (Round = 0; Round < 3; Round++)
    {
        /* client */
        OutBuffer.pvBuffer = Out;
        OutBuffer.cbBuffer = sizeof(Out);
        ClientStatus = InitializeSecurityContextW(ClientCred, HaveClient ? Client : NULL,
                                                  (SEC_WCHAR *)L"HOST/localhost",
                                                  ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY |
                                                  ISC_REQ_CONNECTION, 0, SECURITY_NATIVE_DREP,
                                                  HaveClient ? &InDesc : NULL, 0, Client, &OutDesc,
                                                  &Attributes, &Expiry);
        HaveClient = TRUE;
        ok(ClientStatus == SEC_I_CONTINUE_NEEDED || ClientStatus == SEC_E_OK,
           "Round %lu: client 0x%lx\n", Round, ClientStatus);
        if (ClientStatus != SEC_I_CONTINUE_NEEDED && ClientStatus != SEC_E_OK)
            break;

        /* server */
        memcpy(In, Out, OutBuffer.cbBuffer);
        InBuffer.pvBuffer = In;
        InBuffer.cbBuffer = OutBuffer.cbBuffer;
        OutBuffer.pvBuffer = Out;
        OutBuffer.cbBuffer = sizeof(Out);
        ServerStatus = AcceptSecurityContext(ServerCred, HaveServer ? Server : NULL, &InDesc,
                                             ASC_REQ_CONFIDENTIALITY | ASC_REQ_INTEGRITY |
                                             ASC_REQ_CONNECTION, SECURITY_NATIVE_DREP, Server,
                                             &OutDesc, ServerAttributes, &Expiry);
        if (ServerStatus != SEC_I_CONTINUE_NEEDED)
            break;
        HaveServer = TRUE;
        memcpy(In, Out, OutBuffer.cbBuffer);
        InBuffer.pvBuffer = In;
        InBuffer.cbBuffer = OutBuffer.cbBuffer;
    }
    return ServerStatus;
}

static VOID
TestSealing(PCtxtHandle From, PCtxtHandle To)
{
    SecPkgContext_Sizes Sizes;
    SecBuffer Buffers[2];
    SecBufferDesc Desc;
    BYTE Signature[64], Data[32];
    static const char Text[] = "TSCredentials";
    ULONG Qop = 0;

    ok(QueryContextAttributesW(From, SECPKG_ATTR_SIZES, &Sizes) == SEC_E_OK, "No sizes\n");
    ok(Sizes.cbSecurityTrailer == 16, "cbSecurityTrailer %lu\n", Sizes.cbSecurityTrailer);

    memcpy(Data, Text, sizeof(Text));
    Buffers[0].BufferType = SECBUFFER_TOKEN;
    Buffers[0].pvBuffer = Signature;
    Buffers[0].cbBuffer = sizeof(Signature);
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Data;
    Buffers[1].cbBuffer = sizeof(Text);
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 2;
    Desc.pBuffers = Buffers;
    ok(EncryptMessage(From, 0, &Desc, 0) == SEC_E_OK, "EncryptMessage failed\n");
    ok(memcmp(Data, Text, sizeof(Text)) != 0, "Not encrypted\n");
    ok(DecryptMessage(To, &Desc, 0, &Qop) == SEC_E_OK, "DecryptMessage failed\n");
    ok(memcmp(Data, Text, sizeof(Text)) == 0, "Decrypted '%.*s'\n", (int)sizeof(Text), Data);
}

START_TEST(NtlmServer)
{
    CredHandle ClientCred, ServerCred;
    CtxtHandle Client, Server;
    SECURITY_STATUS Status;
    ULONG Attributes = 0;
    HANDLE Token;
    BYTE UserBuffer[256];
    PTOKEN_USER User = (PTOKEN_USER)UserBuffer;
    WCHAR Name[64], Domain[64];
    DWORD NameLength = ARRAYSIZE(Name), DomainLength = ARRAYSIZE(Domain), Length;
    SID_NAME_USE Use;

    if (!MakeAccount())
        return;

    /* The right password: a context and the user's token */
    Status = Handshake(TEST_PASSWORD, &Client, &Server, &ClientCred, &ServerCred, &Attributes);
    ok(Status == SEC_E_OK, "AcceptSecurityContext returned 0x%lx\n", Status);
    if (Status == SEC_E_OK)
    {
        ok(Attributes & ASC_RET_CONFIDENTIALITY, "Attributes 0x%lx\n", Attributes);
        ok(Attributes & ASC_RET_INTEGRITY, "Attributes 0x%lx\n", Attributes);

        Token = NULL;
        ok(QuerySecurityContextToken(&Server, &Token) == SEC_E_OK, "No token\n");
        if (Token != NULL)
        {
            ok(GetTokenInformation(Token, TokenUser, User, sizeof(UserBuffer), &Length), "No token user\n");
            ok(LookupAccountSidW(NULL, User->User.Sid, Name, &NameLength, Domain, &DomainLength, &Use) &&
               _wcsicmp(Name, TEST_USER) == 0, "Token of '%S'\n", Name);
            CloseHandle(Token);
        }

        /* Sealing both ways: the server has the client's keys */
        TestSealing(&Client, &Server);
        TestSealing(&Server, &Client);

        DeleteSecurityContext(&Server);
    }
    DeleteSecurityContext(&Client);
    FreeCredentialsHandle(&ClientCred);
    FreeCredentialsHandle(&ServerCred);

    /* A wrong password: logon denied */
    Status = Handshake(L"wrong", &Client, &Server, &ClientCred, &ServerCred, &Attributes);
    ok(Status == SEC_E_LOGON_DENIED, "AcceptSecurityContext returned 0x%lx\n", Status);
    DeleteSecurityContext(&Server);
    DeleteSecurityContext(&Client);
    FreeCredentialsHandle(&ClientCred);
    FreeCredentialsHandle(&ServerCred);

    /* Negotiate reaches the same server side */
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_INBOUND, NULL, NULL,
                                 NULL, NULL, &ServerCred, NULL) == SEC_E_OK, "No Negotiate credentials\n");
    FreeCredentialsHandle(&ServerCred);

    NetUserDel(NULL, TEST_USER);
}
