/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the Kerberos package: its LSA messages, and with a
 *              KDC, tickets and contexts that interoperate with MIT's
 *              gss-sample client and server
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <ntstatus.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#define SECURITY_WIN32
#include <security.h>
#include <ntsecapi.h>

/*
 * The KDC test runs when HKLM\SOFTWARE\ReactOS\Tests\Kerberos names a realm
 * whose KDC Lsa\Kerberos\Domains\<Realm>\KdcNames reaches, and:
 *   User, Password       a principal of the realm
 *   Spn, Host, Port      a gss-server of MIT's gss-sample accepting Spn
 *   AcceptorUser, AcceptorPassword, AcceptorPort
 *                        a service principal (with a password) for which this
 *                        test accepts one gss-client connection on the port
 */
#define TEST_KEY L"SOFTWARE\\ReactOS\\Tests\\Kerberos"

/* gss-sample token flags */
#define TOKEN_NOOP          (1 << 0)
#define TOKEN_CONTEXT       (1 << 1)
#define TOKEN_DATA          (1 << 2)
#define TOKEN_MIC           (1 << 3)
#define TOKEN_CONTEXT_NEXT  (1 << 4)
#define TOKEN_WRAPPED       (1 << 5)
#define TOKEN_ENCRYPTED     (1 << 6)
#define TOKEN_SEND_MIC      (1 << 7)

#define CONTEXT_REQ (ISC_REQ_MUTUAL_AUTH | ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY | \
                     ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT)

typedef struct _CONFIG
{
    WCHAR Realm[128], User[128], Password[128], Spn[256], Host[64];
    WCHAR AcceptorUser[256], AcceptorPassword[128];
    DWORD Port, AcceptorPort;
} CONFIG;

static BOOL
ReadString(HKEY Key, PCWSTR Name, PWSTR Value, DWORD Chars)
{
    DWORD Size = Chars * sizeof(WCHAR), Type;

    if (RegQueryValueExW(Key, Name, NULL, &Type, (PBYTE)Value, &Size) || Type != REG_SZ)
        return FALSE;
    Value[Chars - 1] = 0;
    return TRUE;
}

static BOOL
ReadConfig(CONFIG *Config)
{
    DWORD Size, Type;
    HKEY Key;
    BOOL Ret;

    ZeroMemory(Config, sizeof(*Config));
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, TEST_KEY, 0, KEY_READ, &Key))
        return FALSE;
    Ret = ReadString(Key, L"Realm", Config->Realm, ARRAYSIZE(Config->Realm)) &&
          ReadString(Key, L"User", Config->User, ARRAYSIZE(Config->User)) &&
          ReadString(Key, L"Password", Config->Password, ARRAYSIZE(Config->Password)) &&
          ReadString(Key, L"Spn", Config->Spn, ARRAYSIZE(Config->Spn)) &&
          ReadString(Key, L"Host", Config->Host, ARRAYSIZE(Config->Host));
    Size = sizeof(DWORD);
    if (RegQueryValueExW(Key, L"Port", NULL, &Type, (PBYTE)&Config->Port, &Size) || Type != REG_DWORD)
        Ret = FALSE;
    ReadString(Key, L"AcceptorUser", Config->AcceptorUser, ARRAYSIZE(Config->AcceptorUser));
    ReadString(Key, L"AcceptorPassword", Config->AcceptorPassword, ARRAYSIZE(Config->AcceptorPassword));
    Size = sizeof(DWORD);
    RegQueryValueExW(Key, L"AcceptorPort", NULL, &Type, (PBYTE)&Config->AcceptorPort, &Size);
    RegCloseKey(Key);
    return Ret;
}

/* gss-sample framing: one flag byte, a 32-bit big-endian length, the token */
static BOOL
SendAll(SOCKET s, const void *Data, ULONG Length)
{
    const char *p = Data;
    int n;

    while (Length)
    {
        n = send(s, p, Length, 0);
        if (n <= 0)
            return FALSE;
        p += n;
        Length -= n;
    }
    return TRUE;
}

static BOOL
RecvAll(SOCKET s, void *Data, ULONG Length)
{
    char *p = Data;
    int n;

    while (Length)
    {
        n = recv(s, p, Length, 0);
        if (n <= 0)
            return FALSE;
        p += n;
        Length -= n;
    }
    return TRUE;
}

static BOOL
SendToken(SOCKET s, BYTE Flags, const void *Token, ULONG Length)
{
    BYTE Header[5] = { Flags, (BYTE)(Length >> 24), (BYTE)(Length >> 16), (BYTE)(Length >> 8), (BYTE)Length };

    return SendAll(s, Header, sizeof(Header)) && SendAll(s, Token, Length);
}

/* The token is HeapAlloc'd */
static BOOL
RecvToken(SOCKET s, BYTE *Flags, BYTE **Token, ULONG *Length)
{
    BYTE Header[5];

    if (!RecvAll(s, Header, sizeof(Header)))
        return FALSE;
    *Flags = Header[0];
    *Length = ((ULONG)Header[1] << 24) | ((ULONG)Header[2] << 16) | ((ULONG)Header[3] << 8) | Header[4];
    if (*Length > 65536 || !(*Token = HeapAlloc(GetProcessHeap(), 0, *Length + 1)))
        return FALSE;
    return RecvAll(s, *Token, *Length);
}

static SOCKET
Connect(const CONFIG *Config)
{
    struct sockaddr_in Addr;
    char Host[64];
    SOCKET s;

    WideCharToMultiByte(CP_ACP, 0, Config->Host, -1, Host, sizeof(Host), NULL, NULL);
    ZeroMemory(&Addr, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_port = htons((USHORT)Config->Port);
    Addr.sin_addr.s_addr = inet_addr(Host);
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
        return s;
    if (connect(s, (struct sockaddr *)&Addr, sizeof(Addr)))
    {
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

static VOID
MakeIdentity(SEC_WINNT_AUTH_IDENTITY_W *Identity, PCWSTR User, PCWSTR Realm, PCWSTR Password)
{
    ZeroMemory(Identity, sizeof(*Identity));
    Identity->User = (USHORT *)User;
    Identity->UserLength = (ULONG)wcslen(User);
    Identity->Domain = (USHORT *)Realm;
    Identity->DomainLength = (ULONG)wcslen(Realm);
    Identity->Password = (USHORT *)Password;
    Identity->PasswordLength = (ULONG)wcslen(Password);
    Identity->Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
}

/* LSA messages ************************************************************/

static PKERB_QUERY_TKT_CACHE_EX_RESPONSE
QueryCache(VOID)
{
    KERB_QUERY_TKT_CACHE_REQUEST Request;
    PKERB_QUERY_TKT_CACHE_EX_RESPONSE Response = NULL;
    LSA_STRING Name;
    HANDLE Lsa;
    ULONG Package, Length = 0;
    NTSTATUS Status, ProtocolStatus = STATUS_UNSUCCESSFUL;

    if (LsaConnectUntrusted(&Lsa))
        return NULL;
    Name.Buffer = MICROSOFT_KERBEROS_NAME_A;
    Name.Length = (USHORT)strlen(Name.Buffer);
    Name.MaximumLength = Name.Length + 1;
    Status = LsaLookupAuthenticationPackage(Lsa, &Name, &Package);
    ok(Status == STATUS_SUCCESS, "LsaLookupAuthenticationPackage(Kerberos) 0x%lx\n", Status);
    if (Status == STATUS_SUCCESS)
    {
        ZeroMemory(&Request, sizeof(Request));
        Request.MessageType = KerbQueryTicketCacheExMessage;
        Status = LsaCallAuthenticationPackage(Lsa, Package, &Request, sizeof(Request), (PVOID *)&Response,
                                              &Length, &ProtocolStatus);
        ok(Status == STATUS_SUCCESS, "LsaCallAuthenticationPackage 0x%lx\n", Status);
        ok(ProtocolStatus == STATUS_SUCCESS, "KerbQueryTicketCacheExMessage 0x%lx\n", ProtocolStatus);
        if (Response)
            ok(Response->MessageType == KerbQueryTicketCacheExMessage, "MessageType %u\n", Response->MessageType);
        if (ProtocolStatus != STATUS_SUCCESS && Response)
        {
            LsaFreeReturnBuffer(Response);
            Response = NULL;
        }
    }
    LsaDeregisterLogonProcess(Lsa);
    return Response;
}

static VOID
TestLsaPackage(VOID)
{
    PKERB_QUERY_TKT_CACHE_EX_RESPONSE Response = QueryCache();

    if (Response)
    {
        trace("%lu tickets cached\n", Response->CountOfTickets);
        LsaFreeReturnBuffer(Response);
    }
}

static BOOL
HaveTicket(PCWSTR Server)
{
    PKERB_QUERY_TKT_CACHE_EX_RESPONSE Response = QueryCache();
    BOOL Found = FALSE;
    ULONG i, Length = (ULONG)wcslen(Server) * sizeof(WCHAR);

    if (!Response)
        return FALSE;
    for (i = 0; i < Response->CountOfTickets; i++)
    {
        const KERB_TICKET_CACHE_INFO_EX *Info = &Response->Tickets[i];
        trace("ticket %lu: %.*S@%.*S for %.*S@%.*S\n", i,
              Info->ClientName.Length / 2, Info->ClientName.Buffer,
              Info->ClientRealm.Length / 2, Info->ClientRealm.Buffer,
              Info->ServerName.Length / 2, Info->ServerName.Buffer,
              Info->ServerRealm.Length / 2, Info->ServerRealm.Buffer);
        if (Info->ServerName.Length == Length && !_wcsnicmp(Info->ServerName.Buffer, Server, Length / 2))
            Found = TRUE;
    }
    LsaFreeReturnBuffer(Response);
    return Found;
}

/* Against gss-server *****************************************************/

static VOID
TestMessages(SOCKET s, PCtxtHandle Ctxt, PCSTR Which)
{
    static const char Text[] = "Hello from ReactOS over Kerberos";
    SecPkgContext_Sizes Sizes;
    SecBuffer Buffers[3];
    SecBufferDesc Desc = { SECBUFFER_VERSION, 3, Buffers };
    BYTE *Wire, *Mic = NULL, Flags;
    ULONG MicLength, WireLength, Qop;
    SECURITY_STATUS Status;

    Status = QueryContextAttributesW(Ctxt, SECPKG_ATTR_SIZES, &Sizes);
    ok(Status == SEC_E_OK, "%s: sizes 0x%lx\n", Which, Status);
    if (Status != SEC_E_OK)
        return;
    Wire = HeapAlloc(GetProcessHeap(), 0, Sizes.cbSecurityTrailer + sizeof(Text) + Sizes.cbBlockSize);

    /* wrap: the token then the data make up the GSS wrap token */
    Buffers[0].BufferType = SECBUFFER_TOKEN;
    Buffers[0].pvBuffer = Wire;
    Buffers[0].cbBuffer = Sizes.cbSecurityTrailer;
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Wire + Sizes.cbSecurityTrailer;
    Buffers[1].cbBuffer = sizeof(Text) - 1;
    memcpy(Buffers[1].pvBuffer, Text, sizeof(Text) - 1);
    Buffers[2].BufferType = SECBUFFER_PADDING;
    Buffers[2].pvBuffer = Wire + Sizes.cbSecurityTrailer + sizeof(Text) - 1;
    Buffers[2].cbBuffer = Sizes.cbBlockSize;
    Status = EncryptMessage(Ctxt, 0, &Desc, 0);
    ok(Status == SEC_E_OK, "%s: EncryptMessage 0x%lx\n", Which, Status);
    if (Status != SEC_E_OK)
        goto done;
    /* contiguous: move the data up against the token */
    memmove(Wire + Buffers[0].cbBuffer, Buffers[1].pvBuffer, Buffers[1].cbBuffer + Buffers[2].cbBuffer);
    WireLength = Buffers[0].cbBuffer + Buffers[1].cbBuffer + Buffers[2].cbBuffer;
    ok(SendToken(s, TOKEN_DATA | TOKEN_WRAPPED | TOKEN_ENCRYPTED | TOKEN_SEND_MIC, Wire, WireLength),
       "%s: send failed\n", Which);

    /* the server's MIC over the plain text */
    ok(RecvToken(s, &Flags, &Mic, &MicLength) && Flags == TOKEN_MIC, "%s: no MIC (flags %x)\n", Which, Flags);
    if (Mic && Flags == TOKEN_MIC)
    {
        memcpy(Wire, Text, sizeof(Text) - 1);
        Buffers[0].BufferType = SECBUFFER_DATA;
        Buffers[0].pvBuffer = Wire;
        Buffers[0].cbBuffer = sizeof(Text) - 1;
        Buffers[1].BufferType = SECBUFFER_TOKEN;
        Buffers[1].pvBuffer = Mic;
        Buffers[1].cbBuffer = MicLength;
        Desc.cBuffers = 2;
        Qop = 0;
        Status = VerifySignature(Ctxt, &Desc, 0, &Qop);
        ok(Status == SEC_E_OK, "%s: VerifySignature 0x%lx\n", Which, Status);
    }
    SendToken(s, TOKEN_NOOP, NULL, 0);
done:
    if (Mic)
        HeapFree(GetProcessHeap(), 0, Mic);
    HeapFree(GetProcessHeap(), 0, Wire);
}

static VOID
TestClient(const CONFIG *Config, PCWSTR Package)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    SecBuffer In, Out;
    SecBufferDesc InDesc = { SECBUFFER_VERSION, 1, &In }, OutDesc = { SECBUFFER_VERSION, 1, &Out };
    CredHandle Cred;
    CtxtHandle Ctxt;
    SecPkgContext_NamesW Names;
    SECURITY_STATUS Status;
    TimeStamp Expiry;
    BYTE *Token = NULL, Flags, OutToken[49152];
    ULONG TokenLength = 0, Attributes, Round;
    BOOL HaveCtxt = FALSE;
    SOCKET s;
    WCHAR Expect[256];
    char Which[32];

    WideCharToMultiByte(CP_ACP, 0, Package, -1, Which, sizeof(Which), NULL, NULL);
    MakeIdentity(&Identity, Config->User, Config->Realm, Config->Password);
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)Package, SECPKG_CRED_OUTBOUND, NULL, &Identity,
                                       NULL, NULL, &Cred, &Expiry);
    ok(Status == SEC_E_OK, "%s: AcquireCredentialsHandle 0x%lx\n", Which, Status);
    if (Status != SEC_E_OK)
        return;

    s = Connect(Config);
    ok(s != INVALID_SOCKET, "%s: cannot reach gss-server at %S:%lu\n", Which, Config->Host, Config->Port);
    if (s == INVALID_SOCKET)
    {
        FreeCredentialsHandle(&Cred);
        return;
    }
    SendToken(s, TOKEN_NOOP | TOKEN_CONTEXT_NEXT, NULL, 0);

    In.BufferType = Out.BufferType = SECBUFFER_TOKEN;
    for (Round = 0; Round < 4; Round++)
    {
        In.pvBuffer = Token;
        In.cbBuffer = TokenLength;
        Out.pvBuffer = OutToken;
        Out.cbBuffer = sizeof(OutToken);
        Status = InitializeSecurityContextW(HaveCtxt ? NULL : &Cred, HaveCtxt ? &Ctxt : NULL,
                                            (SEC_WCHAR *)Config->Spn, CONTEXT_REQ, 0, SECURITY_NATIVE_DREP,
                                            Token ? &InDesc : NULL, 0, &Ctxt, &OutDesc, &Attributes, &Expiry);
        if (Token)
        {
            HeapFree(GetProcessHeap(), 0, Token);
            Token = NULL;
        }
        ok(Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED, "%s: round %lu: ISC 0x%lx\n", Which, Round, Status);
        if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED)
            break;
        HaveCtxt = TRUE;
        if (Round == 0 && !wcscmp(Package, L"Negotiate"))
            ok(Out.cbBuffer && OutToken[0] == 0x60, "%s: not SPNEGO\n", Which);
        if (Out.cbBuffer)
            SendToken(s, TOKEN_CONTEXT, OutToken, Out.cbBuffer);
        if (Status == SEC_E_OK)
            break;
        if (!RecvToken(s, &Flags, &Token, &TokenLength))
        {
            ok(0, "%s: gss-server closed the connection\n", Which);
            break;
        }
    }
    ok(Status == SEC_E_OK, "%s: no context (0x%lx)\n", Which, Status);
    if (Status == SEC_E_OK)
    {
        ok(Attributes & ISC_RET_MUTUAL_AUTH, "%s: attributes 0x%lx\n", Which, Attributes);
        Status = QueryContextAttributesW(&Ctxt, SECPKG_ATTR_NAMES, &Names);
        ok(Status == SEC_E_OK, "%s: names 0x%lx\n", Which, Status);
        if (Status == SEC_E_OK)
        {
            _snwprintf(Expect, ARRAYSIZE(Expect), L"%s@%s", Config->User, Config->Realm);
            ok(!_wcsicmp(Names.sUserName, Expect), "%s: user %S\n", Which, Names.sUserName);
            FreeContextBuffer(Names.sUserName);
        }
        TestMessages(s, &Ctxt, Which);
    }
    closesocket(s);
    if (HaveCtxt)
        DeleteSecurityContext(&Ctxt);
    FreeCredentialsHandle(&Cred);
}

/* For gss-client *********************************************************/

static VOID
TestAcceptor(const CONFIG *Config)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    SecBuffer In[2], Out;
    SecBufferDesc InDesc = { SECBUFFER_VERSION, 1, In }, OutDesc = { SECBUFFER_VERSION, 1, &Out };
    PWSTR Slash, Realm;
    WCHAR Service[256];
    CredHandle Cred;
    CtxtHandle Ctxt;
    SecPkgContext_NamesW Names;
    SecPkgContext_Sizes Sizes;
    SECURITY_STATUS Status;
    TimeStamp Expiry;
    struct sockaddr_in Addr;
    SOCKET Listener, s;
    fd_set Set;
    struct timeval Timeout = { 180, 0 };
    BYTE *Token = NULL, Flags, OutToken[49152], *Mic;
    ULONG TokenLength, Attributes, Qop;
    BOOL HaveCtxt = FALSE;

    if (!Config->AcceptorUser[0] || !Config->AcceptorPort)
    {
        skip("No acceptor configured\n");
        return;
    }
    /* "http/web.reactos.test@REALM": the user part and the realm */
    wcscpy(Service, Config->AcceptorUser);
    Realm = wcschr(Service, L'@');
    if (Realm)
        *Realm++ = 0;
    else
        Realm = (PWSTR)Config->Realm;
    Slash = wcschr(Service, L'/');
    ok(Slash != NULL, "AcceptorUser is not a service principal\n");

    MakeIdentity(&Identity, Service, Realm, Config->AcceptorPassword);
    Status = AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Kerberos", SECPKG_CRED_INBOUND, NULL, &Identity,
                                       NULL, NULL, &Cred, &Expiry);
    ok(Status == SEC_E_OK, "Acceptor AcquireCredentialsHandle 0x%lx\n", Status);
    if (Status != SEC_E_OK)
        return;

    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ZeroMemory(&Addr, sizeof(Addr));
    Addr.sin_family = AF_INET;
    Addr.sin_port = htons((USHORT)Config->AcceptorPort);
    ok(!bind(Listener, (struct sockaddr *)&Addr, sizeof(Addr)) && !listen(Listener, 1), "Cannot listen\n");
    trace("waiting for gss-client on port %lu\n", Config->AcceptorPort);
    FD_ZERO(&Set);
    FD_SET(Listener, &Set);
    if (select(0, &Set, NULL, NULL, &Timeout) != 1)
    {
        ok(0, "gss-client did not connect\n");
        goto cleanup;
    }
    s = accept(Listener, NULL, NULL);

    /* the client opens with a NOOP|CONTEXT_NEXT */
    ok(RecvToken(s, &Flags, &Token, &TokenLength) && Flags == (TOKEN_NOOP | TOKEN_CONTEXT_NEXT),
       "Unexpected first token %x\n", Flags);
    HeapFree(GetProcessHeap(), 0, Token);
    Token = NULL;

    In[0].BufferType = Out.BufferType = SECBUFFER_TOKEN;
    do
    {
        if (!RecvToken(s, &Flags, &Token, &TokenLength) || !(Flags & TOKEN_CONTEXT))
        {
            ok(0, "No context token (flags %x)\n", Flags);
            Status = SEC_E_INTERNAL_ERROR;
            break;
        }
        In[0].pvBuffer = Token;
        In[0].cbBuffer = TokenLength;
        Out.pvBuffer = OutToken;
        Out.cbBuffer = sizeof(OutToken);
        Status = AcceptSecurityContext(&Cred, HaveCtxt ? &Ctxt : NULL, &InDesc, ASC_REQ_MUTUAL_AUTH |
                                       ASC_REQ_CONFIDENTIALITY | ASC_REQ_INTEGRITY, SECURITY_NATIVE_DREP,
                                       &Ctxt, &OutDesc, &Attributes, &Expiry);
        HeapFree(GetProcessHeap(), 0, Token);
        Token = NULL;
        ok(Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED, "ASC 0x%lx\n", Status);
        if (Status == SEC_E_OK || Status == SEC_I_CONTINUE_NEEDED)
            HaveCtxt = TRUE;
        if (Out.cbBuffer)
            SendToken(s, TOKEN_CONTEXT, OutToken, Out.cbBuffer);
    } while (Status == SEC_I_CONTINUE_NEEDED);

    if (Status == SEC_E_OK)
    {
        WCHAR Expect[256];

        Status = QueryContextAttributesW(&Ctxt, SECPKG_ATTR_NAMES, &Names);
        ok(Status == SEC_E_OK, "Acceptor names 0x%lx\n", Status);
        if (Status == SEC_E_OK)
        {
            _snwprintf(Expect, ARRAYSIZE(Expect), L"%s@%s", Config->User, Config->Realm);
            ok(!_wcsicmp(Names.sUserName, Expect), "Client %S\n", Names.sUserName);
            FreeContextBuffer(Names.sUserName);
        }

        /* a wrapped message: unwrap it as a stream, sign the plain text */
        ok(RecvToken(s, &Flags, &Token, &TokenLength) && (Flags & TOKEN_WRAPPED), "No wrapped data (%x)\n", Flags);
        if (Token && (Flags & TOKEN_WRAPPED))
        {
            In[0].BufferType = SECBUFFER_STREAM;
            In[0].pvBuffer = Token;
            In[0].cbBuffer = TokenLength;
            In[1].BufferType = SECBUFFER_DATA;
            In[1].pvBuffer = NULL;
            In[1].cbBuffer = 0;
            InDesc.cBuffers = 2;
            Status = DecryptMessage(&Ctxt, &InDesc, 0, &Qop);
            ok(Status == SEC_E_OK, "DecryptMessage 0x%lx\n", Status);
            if (Status == SEC_E_OK)
            {
                trace("gss-client says '%.*s'\n", (int)In[1].cbBuffer, (char *)In[1].pvBuffer);
                QueryContextAttributesW(&Ctxt, SECPKG_ATTR_SIZES, &Sizes);
                Mic = HeapAlloc(GetProcessHeap(), 0, Sizes.cbMaxSignature);
                In[0] = In[1];
                In[1].BufferType = SECBUFFER_TOKEN;
                In[1].pvBuffer = Mic;
                In[1].cbBuffer = Sizes.cbMaxSignature;
                Status = MakeSignature(&Ctxt, 0, &InDesc, 0);
                ok(Status == SEC_E_OK, "MakeSignature 0x%lx\n", Status);
                if (Status == SEC_E_OK)
                    SendToken(s, (Flags & TOKEN_SEND_MIC) ? TOKEN_MIC : TOKEN_NOOP, Mic, In[1].cbBuffer);
                HeapFree(GetProcessHeap(), 0, Mic);
            }
            HeapFree(GetProcessHeap(), 0, Token);
            Token = NULL;
        }
        /* the closing NOOP */
        if (RecvToken(s, &Flags, &Token, &TokenLength))
            HeapFree(GetProcessHeap(), 0, Token);
    }
    closesocket(s);
    if (HaveCtxt)
        DeleteSecurityContext(&Ctxt);
cleanup:
    closesocket(Listener);
    FreeCredentialsHandle(&Cred);
}

START_TEST(Kerberos)
{
    CONFIG Config;
    WSADATA Wsa;
    WCHAR Krbtgt[160];

    TestLsaPackage();

    if (!ReadConfig(&Config))
    {
        skip("No KDC configured in HKLM\\%S\n", TEST_KEY);
        return;
    }
    WSAStartup(MAKEWORD(2, 2), &Wsa);

    TestClient(&Config, L"Kerberos");
    _snwprintf(Krbtgt, ARRAYSIZE(Krbtgt), L"krbtgt/%s", Config.Realm);
    ok(HaveTicket(Krbtgt), "No TGT in the cache\n");
    ok(HaveTicket(Config.Spn), "No service ticket for %S in the cache\n", Config.Spn);

    TestClient(&Config, L"Negotiate");
    TestAcceptor(&Config);

    WSACleanup();
}
