/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the Negotiate package: SPNEGO framing, NTLM inside
 *              it and bare, and the forwarding to the selected package
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <lm.h>
#define SECURITY_WIN32
#include <security.h>

#define TEST_USER L"negotest"
#define TEST_PASSWORD L"Nego-Test-42!"

#define REQ_FLAGS (ISC_REQ_CONFIDENTIALITY | ISC_REQ_INTEGRITY | ISC_REQ_CONNECTION | \
                   ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_MUTUAL_AUTH)
/* What the CredSSP server of termsrv asks for */
#define ASC_FLAGS (ASC_REQ_ALLOCATE_MEMORY | ASC_REQ_MUTUAL_AUTH | ASC_REQ_CONFIDENTIALITY | \
                   ASC_REQ_INTEGRITY | ASC_REQ_SEQUENCE_DETECT | ASC_REQ_REPLAY_DETECT | \
                   ASC_REQ_CONNECTION | ASC_REQ_DELEGATE)

static const BYTE OidSpnego[] = {0x06,0x06,0x2b,0x06,0x01,0x05,0x05,0x02};
static const BYTE OidNtlm[]   = {0x06,0x0a,0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x02,0x0a};
static const BYTE OidNegoex[] = {0x06,0x0a,0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x02,0x1e};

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

static VOID
MakeIdentity(SEC_WINNT_AUTH_IDENTITY_W *Identity, WCHAR *Computer, DWORD Size)
{
    GetComputerNameW(Computer, &Size);
    ZeroMemory(Identity, sizeof(*Identity));
    Identity->User = (USHORT *)TEST_USER;
    Identity->UserLength = (ULONG)wcslen(TEST_USER);
    Identity->Domain = (USHORT *)Computer;
    Identity->DomainLength = Size;
    Identity->Password = (USHORT *)TEST_PASSWORD;
    Identity->PasswordLength = (ULONG)wcslen(TEST_PASSWORD);
    Identity->Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
}

/* DER *********************************************************************/

typedef struct _DER
{
    const BYTE *Data;
    ULONG Length;
} DER;

static BOOL
DerNext(DER *Der, BYTE *Tag, DER *Content, DER *Whole)
{
    ULONG Length = 0, Count, Header = 2;
    const BYTE *p = Der->Data;

    if (Der->Length < 2)
        return FALSE;
    *Tag = p[0];
    if (p[1] < 0x80)
        Length = p[1];
    else
    {
        Count = p[1] & 0x7f;
        if (Count < 1 || Count > 3 || Der->Length < 2 + Count)
            return FALSE;
        while (Count--)
            Length = (Length << 8) | p[Header++];
    }
    if (Der->Length - Header < Length)
        return FALSE;
    Content->Data = p + Header;
    Content->Length = Length;
    if (Whole)
    {
        Whole->Data = p;
        Whole->Length = Header + Length;
    }
    Der->Data += Header + Length;
    Der->Length -= Header + Length;
    return TRUE;
}

/* The [n] field of a NegTokenInit or NegTokenResp sequence */
static BOOL
GetField(const BYTE *Token, ULONG Length, BOOL Init, BYTE Field, DER *Result)
{
    DER Der = { Token, Length }, Content, Whole, Seq;
    BYTE Tag;

    if (!DerNext(&Der, &Tag, &Content, NULL))
        return FALSE;
    if (Init)
    {
        if (Tag != 0x60 || !DerNext(&Content, &Tag, &Seq, &Whole) || Tag != 0x06 ||
            Whole.Length != sizeof(OidSpnego) || memcmp(Whole.Data, OidSpnego, sizeof(OidSpnego)))
            return FALSE;
        if (!DerNext(&Content, &Tag, &Seq, NULL) || Tag != 0xa0)
            return FALSE;
        Content = Seq;
    }
    else if (Tag != 0xa1)
        return FALSE;
    if (!DerNext(&Content, &Tag, &Seq, NULL) || Tag != 0x30)
        return FALSE;
    while (Seq.Length)
    {
        if (!DerNext(&Seq, &Tag, &Content, NULL))
            return FALSE;
        if (Tag == (0xa0 | Field))
        {
            *Result = Content;
            return TRUE;
        }
    }
    return FALSE;
}

/* OCTET STRING contents of a field */
static BOOL
GetOctets(const BYTE *Token, ULONG Length, BOOL Init, BYTE Field, DER *Result)
{
    DER Field_, Content;
    BYTE Tag;

    if (!GetField(Token, Length, Init, Field, &Field_))
        return FALSE;
    if (!DerNext(&Field_, &Tag, &Content, NULL) || Tag != 0x04)
        return FALSE;
    *Result = Content;
    return TRUE;
}

static int
GetNegState(const BYTE *Token, ULONG Length)
{
    DER Field, Content;
    BYTE Tag;

    if (!GetField(Token, Length, FALSE, 0, &Field) || !DerNext(&Field, &Tag, &Content, NULL) ||
        Tag != 0x0a || Content.Length != 1)
        return -1;
    return Content.Data[0];
}

static ULONG
PutHeader(BYTE *p, BYTE Tag, ULONG Length)
{
    p[0] = Tag;
    if (Length < 0x80)
    {
        p[1] = (BYTE)Length;
        return 2;
    }
    p[1] = 0x82;
    p[2] = (BYTE)(Length >> 8);
    p[3] = (BYTE)Length;
    return 4;
}

/* Wraps data in a tag */
static ULONG
Wrap(BYTE *Out, BYTE Tag, const BYTE *Data, ULONG Length)
{
    ULONG n = PutHeader(Out, Tag, Length);
    memmove(Out + n, Data, Length);
    return n + Length;
}

/* NegTokenResp { [2] responseToken, [3] mechListMIC } */
static ULONG
MakeResp(BYTE *Out, const BYTE *Token, ULONG TokenLength, const BYTE *Mic, ULONG MicLength)
{
    BYTE Seq[2048], Tmp[2048];
    ULONG n = 0, m;

    if (Token)
    {
        m = Wrap(Tmp, 0x04, Token, TokenLength);
        n += Wrap(Seq + n, 0xa2, Tmp, m);
    }
    if (Mic)
    {
        m = Wrap(Tmp, 0x04, Mic, MicLength);
        n += Wrap(Seq + n, 0xa3, Tmp, m);
    }
    m = Wrap(Tmp, 0x30, Seq, n);
    return Wrap(Out, 0xa1, Tmp, m);
}

/* Helpers *****************************************************************/

typedef struct _PEER
{
    CredHandle Cred;
    CtxtHandle Ctxt;
    BOOL HaveCtxt;
    BYTE Token[8192];
    ULONG TokenLength;
    SECURITY_STATUS Status;
    ULONG Attributes;
} PEER;

static VOID
ClientStep(PEER *Client, const PEER *From, PCWSTR Target)
{
    SecBuffer In, Out;
    SecBufferDesc InDesc = { SECBUFFER_VERSION, 1, &In }, OutDesc = { SECBUFFER_VERSION, 1, &Out };
    TimeStamp Expiry;

    In.BufferType = Out.BufferType = SECBUFFER_TOKEN;
    if (From)
    {
        In.pvBuffer = (PVOID)From->Token;
        In.cbBuffer = From->TokenLength;
    }
    Out.pvBuffer = Client->Token;
    Out.cbBuffer = sizeof(Client->Token);
    Client->Status = InitializeSecurityContextW(Client->HaveCtxt ? NULL : &Client->Cred,
                                                Client->HaveCtxt ? &Client->Ctxt : NULL,
                                                (SEC_WCHAR *)Target, REQ_FLAGS, 0, SECURITY_NATIVE_DREP,
                                                From ? &InDesc : NULL, 0, &Client->Ctxt, &OutDesc,
                                                &Client->Attributes, &Expiry);
    if (Client->Status == SEC_E_OK || Client->Status == SEC_I_CONTINUE_NEEDED)
        Client->HaveCtxt = TRUE;
    Client->TokenLength = Out.cbBuffer;
}

/* The server allocates its token, as the CredSSP server does */
static VOID
ServerStep(PEER *Server, const PEER *From)
{
    SecBuffer In, Out;
    SecBufferDesc InDesc = { SECBUFFER_VERSION, 1, &In }, OutDesc = { SECBUFFER_VERSION, 1, &Out };
    TimeStamp Expiry;

    In.BufferType = Out.BufferType = SECBUFFER_TOKEN;
    In.pvBuffer = (PVOID)From->Token;
    In.cbBuffer = From->TokenLength;
    Out.pvBuffer = NULL;
    Out.cbBuffer = 0;
    Server->Status = AcceptSecurityContext(&Server->Cred, Server->HaveCtxt ? &Server->Ctxt : NULL, &InDesc,
                                           ASC_FLAGS, SECURITY_NATIVE_DREP, &Server->Ctxt, &OutDesc,
                                           &Server->Attributes, &Expiry);
    if (Server->Status == SEC_E_OK || Server->Status == SEC_I_CONTINUE_NEEDED)
        Server->HaveCtxt = TRUE;
    Server->TokenLength = 0;
    if (Out.pvBuffer)
    {
        ok(Server->Attributes & ASC_RET_ALLOCATED_MEMORY, "Attributes 0x%lx\n", Server->Attributes);
        if (Out.cbBuffer <= sizeof(Server->Token))
        {
            memcpy(Server->Token, Out.pvBuffer, Out.cbBuffer);
            Server->TokenLength = Out.cbBuffer;
        }
        FreeContextBuffer(Out.pvBuffer);
    }
}

static VOID
TestSealing(PCtxtHandle From, PCtxtHandle To, PCSTR Which)
{
    SecPkgContext_Sizes Sizes;
    SecBuffer Buffers[2];
    SecBufferDesc Desc = { SECBUFFER_VERSION, 2, Buffers };
    BYTE Signature[64], Data[32];
    static const char Text[] = "TSCredentials";
    ULONG Qop = 0;

    ok(QueryContextAttributesW(From, SECPKG_ATTR_SIZES, &Sizes) == SEC_E_OK, "%s: no sizes\n", Which);
    memcpy(Data, Text, sizeof(Text));
    Buffers[0].BufferType = SECBUFFER_TOKEN;
    Buffers[0].pvBuffer = Signature;
    Buffers[0].cbBuffer = sizeof(Signature);
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Data;
    Buffers[1].cbBuffer = sizeof(Text);
    ok(EncryptMessage(From, 0, &Desc, 0) == SEC_E_OK, "%s: EncryptMessage failed\n", Which);
    ok(memcmp(Data, Text, sizeof(Text)) != 0, "%s: not encrypted\n", Which);
    ok(DecryptMessage(To, &Desc, 0, &Qop) == SEC_E_OK, "%s: DecryptMessage failed\n", Which);
    ok(memcmp(Data, Text, sizeof(Text)) == 0, "%s: decrypted '%.*s'\n", Which, (int)sizeof(Text), Data);
}

static VOID
CheckToken(PCtxtHandle Server)
{
    BYTE UserBuffer[256];
    PTOKEN_USER User = (PTOKEN_USER)UserBuffer;
    WCHAR Name[64], Domain[64];
    DWORD NameLength = ARRAYSIZE(Name), DomainLength = ARRAYSIZE(Domain), Length;
    SID_NAME_USE Use;
    HANDLE Token = NULL;

    ok(QuerySecurityContextToken(Server, &Token) == SEC_E_OK, "QuerySecurityContextToken failed\n");
    if (!Token)
        return;
    ok(GetTokenInformation(Token, TokenUser, User, sizeof(UserBuffer), &Length), "No token user\n");
    ok(LookupAccountSidW(NULL, User->User.Sid, Name, &NameLength, Domain, &DomainLength, &Use) &&
       _wcsicmp(Name, TEST_USER) == 0, "Token of '%S'\n", Name);
    CloseHandle(Token);
}

static VOID
CheckNegotiationInfo(PCtxtHandle Ctxt, PCWSTR Package)
{
    SecPkgContext_NegotiationInfoW Info;

    ZeroMemory(&Info, sizeof(Info));
    ok(QueryContextAttributesW(Ctxt, SECPKG_ATTR_NEGOTIATION_INFO, &Info) == SEC_E_OK, "No negotiation info\n");
    ok(Info.NegotiationState == SECPKG_NEGOTIATION_COMPLETE, "NegotiationState %lu\n", Info.NegotiationState);
    ok(Info.PackageInfo && !wcscmp(Info.PackageInfo->Name, Package), "Package %S\n",
       Info.PackageInfo ? Info.PackageInfo->Name : L"(null)");
    if (Info.PackageInfo)
        FreeContextBuffer(Info.PackageInfo);
}

/* Tests *******************************************************************/

static VOID
TestPackageInfo(VOID)
{
    PSecPkgInfoW Info;

    ok(QuerySecurityPackageInfoW((SEC_WCHAR *)L"Negotiate", &Info) == SEC_E_OK, "No Negotiate\n");
    if (Info)
    {
        ok(Info->cbMaxToken == 48256, "Negotiate cbMaxToken %lu\n", Info->cbMaxToken);
        FreeContextBuffer(Info);
    }
    ok(QuerySecurityPackageInfoW((SEC_WCHAR *)L"Kerberos", &Info) == SEC_E_OK, "No Kerberos\n");
    if (Info)
    {
        ok(Info->cbMaxToken == 48000, "Kerberos cbMaxToken %lu\n", Info->cbMaxToken);
        ok(Info->wRPCID == RPC_C_AUTHN_GSS_KERBEROS, "wRPCID %u\n", Info->wRPCID);
        FreeContextBuffer(Info);
    }
}

/* Negotiate to Negotiate: SPNEGO with NTLM inside, as mstsc talks to termsrv */
static VOID
TestSpnegoNtlm(VOID)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1];
    PEER Client = { 0 }, Server = { 0 };
    DER Field, Content, Whole;
    ULONG Round;
    BYTE Tag;

    MakeIdentity(&Identity, Computer, ARRAYSIZE(Computer));
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_OUTBOUND, NULL, &Identity,
                                 NULL, NULL, &Client.Cred, NULL) == SEC_E_OK, "No client credentials\n");
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_INBOUND, NULL, NULL,
                                 NULL, NULL, &Server.Cred, NULL) == SEC_E_OK, "No server credentials\n");

    /* NegTokenInit: a local account gets an NTLM-only mechanism list */
    ClientStep(&Client, NULL, L"TERMSRV/localhost");
    ok(Client.Status == SEC_I_CONTINUE_NEEDED, "First ISC 0x%lx\n", Client.Status);
    ok(Client.TokenLength > 0 && Client.Token[0] == 0x60, "Not a NegTokenInit: %02x\n", Client.Token[0]);
    ok(GetField(Client.Token, Client.TokenLength, TRUE, 0, &Field), "No mechTypes\n");
    ok(DerNext(&Field, &Tag, &Content, NULL) && Tag == 0x30 && Content.Length == sizeof(OidNtlm) &&
       !memcmp(Content.Data, OidNtlm, sizeof(OidNtlm)), "mechTypes is not NTLM alone\n");
    ok(GetOctets(Client.Token, Client.TokenLength, TRUE, 2, &Content) && Content.Length >= 8 &&
       !memcmp(Content.Data, "NTLMSSP", 8), "No NTLM NEGOTIATE as mechToken\n");

    /* NegTokenResp: accept-incomplete, NTLM, the CHALLENGE */
    ServerStep(&Server, &Client);
    ok(Server.Status == SEC_I_CONTINUE_NEEDED, "First ASC 0x%lx\n", Server.Status);
    ok(GetNegState(Server.Token, Server.TokenLength) == 1, "negState %d\n",
       GetNegState(Server.Token, Server.TokenLength));
    ok(GetField(Server.Token, Server.TokenLength, FALSE, 1, &Field) && DerNext(&Field, &Tag, &Content, &Whole) &&
       Whole.Length == sizeof(OidNtlm) && !memcmp(Whole.Data, OidNtlm, sizeof(OidNtlm)), "supportedMech is not NTLM\n");
    ok(GetOctets(Server.Token, Server.TokenLength, FALSE, 2, &Content) && Content.Length >= 8 &&
       !memcmp(Content.Data, "NTLMSSP", 8), "No NTLM CHALLENGE\n");

    /* AUTHENTICATE with the mechListMIC */
    ClientStep(&Client, &Server, L"TERMSRV/localhost");
    ok(Client.Status == SEC_E_OK, "Second ISC 0x%lx\n", Client.Status);
    ok(GetOctets(Client.Token, Client.TokenLength, FALSE, 2, &Content), "No AUTHENTICATE\n");
    ok(GetOctets(Client.Token, Client.TokenLength, FALSE, 3, &Content) && Content.Length == 16, "No mechListMIC\n");

    ServerStep(&Server, &Client);
    ok(Server.Status == SEC_E_OK, "Second ASC 0x%lx\n", Server.Status);
    ok(GetNegState(Server.Token, Server.TokenLength) == 0, "negState %d\n",
       GetNegState(Server.Token, Server.TokenLength));
    ok(GetOctets(Server.Token, Server.TokenLength, FALSE, 3, &Content) && Content.Length == 16,
       "No server mechListMIC\n");

    /* The client checks the server's MIC */
    if (Server.TokenLength)
    {
        ClientStep(&Client, &Server, L"TERMSRV/localhost");
        ok(Client.Status == SEC_E_OK, "Final ISC 0x%lx\n", Client.Status);
        ok(Client.TokenLength == 0, "Final token of %lu bytes\n", Client.TokenLength);
    }

    if (Server.Status == SEC_E_OK && Client.Status == SEC_E_OK)
    {
        CheckToken(&Server.Ctxt);
        CheckNegotiationInfo(&Client.Ctxt, L"NTLM");
        CheckNegotiationInfo(&Server.Ctxt, L"NTLM");
        /* The MICs left the RC4 state as it was */
        TestSealing(&Client.Ctxt, &Server.Ctxt, "client to server");
        TestSealing(&Server.Ctxt, &Client.Ctxt, "server to client");
        TestSealing(&Client.Ctxt, &Server.Ctxt, "client to server again");
    }

    if (Client.HaveCtxt) DeleteSecurityContext(&Client.Ctxt);
    if (Server.HaveCtxt) DeleteSecurityContext(&Server.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    FreeCredentialsHandle(&Server.Cred);

    /* A tampered MIC is refused */
    ZeroMemory(&Client, sizeof(Client));
    ZeroMemory(&Server, sizeof(Server));
    AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_OUTBOUND, NULL, &Identity,
                              NULL, NULL, &Client.Cred, NULL);
    AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_INBOUND, NULL, NULL,
                              NULL, NULL, &Server.Cred, NULL);
    for (Round = 0; Round < 2; Round++)
    {
        ClientStep(&Client, Round ? &Server : NULL, L"TERMSRV/localhost");
        if (Round == 1 && Client.TokenLength > 4)
            Client.Token[Client.TokenLength - 1] ^= 0xff; /* the MIC comes last */
        ServerStep(&Server, &Client);
    }
    ok(Server.Status == SEC_E_MESSAGE_ALTERED, "Tampered MIC: ASC 0x%lx\n", Server.Status);
    if (Client.HaveCtxt) DeleteSecurityContext(&Client.Ctxt);
    if (Server.HaveCtxt) DeleteSecurityContext(&Server.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    FreeCredentialsHandle(&Server.Cred);
}

/* Bare NTLMSSP to the Negotiate acceptor, as FreeRDP sends it */
static VOID
TestRawNtlm(VOID)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1];
    PEER Client = { 0 }, Server = { 0 };
    ULONG Round;

    MakeIdentity(&Identity, Computer, ARRAYSIZE(Computer));
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"NTLM", SECPKG_CRED_OUTBOUND, NULL, &Identity,
                                 NULL, NULL, &Client.Cred, NULL) == SEC_E_OK, "No client credentials\n");
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_INBOUND, NULL, NULL,
                                 NULL, NULL, &Server.Cred, NULL) == SEC_E_OK, "No server credentials\n");
    for (Round = 0; Round < 3; Round++)
    {
        ClientStep(&Client, Round ? &Server : NULL, L"TERMSRV/localhost");
        if (Client.Status != SEC_I_CONTINUE_NEEDED && Client.Status != SEC_E_OK)
            break;
        ServerStep(&Server, &Client);
        if (Server.Status != SEC_I_CONTINUE_NEEDED)
            break;
        ok(Server.TokenLength >= 8 && !memcmp(Server.Token, "NTLMSSP", 8), "The reply is not bare NTLMSSP\n");
    }
    ok(Server.Status == SEC_E_OK, "ASC 0x%lx\n", Server.Status);
    if (Server.Status == SEC_E_OK)
    {
        CheckToken(&Server.Ctxt);
        TestSealing(&Client.Ctxt, &Server.Ctxt, "raw client to server");
        TestSealing(&Server.Ctxt, &Client.Ctxt, "raw server to client");
    }
    if (Client.HaveCtxt) DeleteSecurityContext(&Client.Ctxt);
    if (Server.HaveCtxt) DeleteSecurityContext(&Server.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    FreeCredentialsHandle(&Server.Cred);
}

/* NTLM is not the initiator's first mechanism (NEGOEX is, as newer Windows
 * clients send): the optimistic token is dropped, a MIC is requested */
static VOID
TestNotFirst(VOID)
{
    SEC_WINNT_AUTH_IDENTITY_W Identity;
    WCHAR Computer[MAX_COMPUTERNAME_LENGTH + 1];
    PEER Client = { 0 }, Server = { 0 }, Wrapped = { 0 };
    BYTE List[64], Seq[256], Tmp[256], Init[256];
    ULONG ListLength, n, m;
    DER Field, Content, Whole;
    BYTE Tag, Mic[64];
    static const BYTE Bogus[] = { 0x4e, 0x45, 0x47, 0x4f, 0x45, 0x58, 0x54, 0x53 };
    SecBuffer Buffers[2];
    SecBufferDesc Desc = { SECBUFFER_VERSION, 2, Buffers };

    MakeIdentity(&Identity, Computer, ARRAYSIZE(Computer));
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"NTLM", SECPKG_CRED_OUTBOUND, NULL, &Identity,
                                 NULL, NULL, &Client.Cred, NULL) == SEC_E_OK, "No client credentials\n");
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_INBOUND, NULL, NULL,
                                 NULL, NULL, &Server.Cred, NULL) == SEC_E_OK, "No server credentials\n");

    /* mechTypes { NEGOEX, NTLM }, mechToken for NEGOEX */
    memcpy(List + 2, OidNegoex, sizeof(OidNegoex));
    memcpy(List + 2 + sizeof(OidNegoex), OidNtlm, sizeof(OidNtlm));
    List[0] = 0x30;
    List[1] = sizeof(OidNegoex) + sizeof(OidNtlm);
    ListLength = 2 + List[1];
    n = Wrap(Seq, 0xa0, List, ListLength);
    m = Wrap(Tmp, 0x04, Bogus, sizeof(Bogus));
    n += Wrap(Seq + n, 0xa2, Tmp, m);
    m = Wrap(Tmp, 0x30, Seq, n);
    n = Wrap(Seq, 0xa0, Tmp, m);
    memcpy(Tmp, OidSpnego, sizeof(OidSpnego));
    memcpy(Tmp + sizeof(OidSpnego), Seq, n);
    Wrapped.TokenLength = Wrap(Init, 0x60, Tmp, sizeof(OidSpnego) + n);
    memcpy(Wrapped.Token, Init, Wrapped.TokenLength);

    ServerStep(&Server, &Wrapped);
    ok(Server.Status == SEC_I_CONTINUE_NEEDED, "First ASC 0x%lx\n", Server.Status);
    ok(GetNegState(Server.Token, Server.TokenLength) == 3, "negState %d, not request-mic\n",
       GetNegState(Server.Token, Server.TokenLength));
    ok(GetField(Server.Token, Server.TokenLength, FALSE, 1, &Field) && DerNext(&Field, &Tag, &Content, &Whole) &&
       Whole.Length == sizeof(OidNtlm) && !memcmp(Whole.Data, OidNtlm, sizeof(OidNtlm)), "supportedMech is not NTLM\n");
    ok(!GetField(Server.Token, Server.TokenLength, FALSE, 2, &Field), "A responseToken for a dropped token\n");

    /* NEGOTIATE, in a NegTokenResp */
    ClientStep(&Client, NULL, L"TERMSRV/localhost");
    Wrapped.TokenLength = MakeResp(Wrapped.Token, Client.Token, Client.TokenLength, NULL, 0);
    ServerStep(&Server, &Wrapped);
    ok(Server.Status == SEC_I_CONTINUE_NEEDED, "Second ASC 0x%lx\n", Server.Status);
    ok(GetOctets(Server.Token, Server.TokenLength, FALSE, 2, &Content), "No CHALLENGE\n");
    if (Server.Status != SEC_I_CONTINUE_NEEDED)
        goto done;

    /* AUTHENTICATE */
    memcpy(Wrapped.Token, Content.Data, Content.Length);
    Wrapped.TokenLength = Content.Length;
    ClientStep(&Client, &Wrapped, L"TERMSRV/localhost");
    ok(Client.Status == SEC_E_OK, "ISC 0x%lx\n", Client.Status);

    /* the MIC over the initiator's mechTypes */
    Buffers[0].BufferType = SECBUFFER_DATA;
    Buffers[0].pvBuffer = List;
    Buffers[0].cbBuffer = ListLength;
    Buffers[1].BufferType = SECBUFFER_TOKEN;
    Buffers[1].pvBuffer = Mic;
    Buffers[1].cbBuffer = sizeof(Mic);
    ok(MakeSignature(&Client.Ctxt, 0, &Desc, 0) == SEC_E_OK, "MakeSignature failed\n");

    Wrapped.TokenLength = MakeResp(Wrapped.Token, Client.Token, Client.TokenLength, Mic, Buffers[1].cbBuffer);
    ServerStep(&Server, &Wrapped);
    ok(Server.Status == SEC_E_OK, "Final ASC 0x%lx\n", Server.Status);
    ok(GetNegState(Server.Token, Server.TokenLength) == 0, "negState %d\n",
       GetNegState(Server.Token, Server.TokenLength));
    ok(GetOctets(Server.Token, Server.TokenLength, FALSE, 3, &Content) && Content.Length == 16,
       "No server mechListMIC\n");
    if (Server.Status == SEC_E_OK)
        CheckToken(&Server.Ctxt);

done:
    if (Client.HaveCtxt) DeleteSecurityContext(&Client.Ctxt);
    if (Server.HaveCtxt) DeleteSecurityContext(&Server.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    FreeCredentialsHandle(&Server.Cred);
}

static VOID
TestPackageList(VOID)
{
    SEC_WINNT_AUTH_IDENTITY_EXW Id;
    CredHandle Cred;

    ZeroMemory(&Id, sizeof(Id));
    Id.Version = SEC_WINNT_AUTH_IDENTITY_VERSION;
    Id.Length = sizeof(Id);
    Id.User = (USHORT *)L"winetest";
    Id.UserLength = 8;
    Id.Domain = (USHORT *)L"winetest";
    Id.DomainLength = 8;
    Id.Password = (USHORT *)L"winetest";
    Id.PasswordLength = 8;
    Id.Flags = SEC_WINNT_AUTH_IDENTITY_UNICODE;
    Id.PackageList = (USHORT *)L"kerberos,!ntlm";
    Id.PackageListLength = 14;
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_OUTBOUND, NULL, &Id,
                                 NULL, NULL, &Cred, NULL) == SEC_E_OK, "Kerberos only\n");
    FreeCredentialsHandle(&Cred);
    Id.Length = 0;
    Id.PackageList = NULL;
    Id.PackageListLength = 0;
    ok(AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)L"Negotiate", SECPKG_CRED_OUTBOUND, NULL, &Id,
                                 NULL, NULL, &Cred, NULL) == SEC_E_OK, "Length 0\n");
    FreeCredentialsHandle(&Cred);
}

START_TEST(Negotiate)
{
    TestPackageInfo();
    TestPackageList();
    if (!MakeAccount())
        return;
    TestSpnegoNtlm();
    TestRawNtlm();
    TestNotFirst();
    NetUserDel(NULL, TEST_USER);
}
