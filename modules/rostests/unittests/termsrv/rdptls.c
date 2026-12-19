/*
 * PROJECT:     ReactOS Terminal Services unit tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     TLS security layer: server certificate and record stream
 */

#include "rdptls.h"
#include <apitest.h>

#define TEST_CONTAINER L"termsrv_rdp_unittest_tls"
#define TEST_SUBJECT L"termsrv-test.example"

typedef struct _CLIENT
{
    SOCKET Socket;
    CredHandle Cred;
    CtxtHandle Ctxt;
    SecPkgContext_StreamSizes Sizes;
    BOOL Ready;
    BYTE Echo[64];
    ULONG EchoLength;
} CLIENT;

static VOID
TestCertificate(PCCERT_CONTEXT *Out)
{
    PCCERT_CONTEXT Cert, Found;
    HCERTSTORE Store;
    WCHAR Name[128];
    PCERT_EXTENSION Extension;
    PCERT_ENHKEY_USAGE Usage;
    DWORD Size;
    LONG Days;
    ULARGE_INTEGER From, To;

    *Out = NULL;
    Cert = TermSrvTlsCreateCertificate(TEST_SUBJECT, TEST_CONTAINER, 0, 180);
    ok(Cert != NULL, "TermSrvTlsCreateCertificate failed (%lu)\n", GetLastError());
    if (Cert == NULL)
        return;

    ok(CertGetNameStringW(Cert, CERT_NAME_ATTR_TYPE, 0, szOID_COMMON_NAME, Name, ARRAYSIZE(Name)) > 1 &&
       wcscmp(Name, TEST_SUBJECT) == 0, "Subject '%S'\n", Name);
    ok(CertCompareCertificateName(X509_ASN_ENCODING, &Cert->pCertInfo->Subject, &Cert->pCertInfo->Issuer),
       "Not self-signed\n");
    ok(CertVerifyTimeValidity(NULL, Cert->pCertInfo) == 0, "Not valid now\n");
    From.LowPart = Cert->pCertInfo->NotBefore.dwLowDateTime;
    From.HighPart = Cert->pCertInfo->NotBefore.dwHighDateTime;
    To.LowPart = Cert->pCertInfo->NotAfter.dwLowDateTime;
    To.HighPart = Cert->pCertInfo->NotAfter.dwHighDateTime;
    Days = (LONG)((To.QuadPart - From.QuadPart) / (24 * 3600 * 10000000ULL));
    ok(Days == 180, "Valid for %ld days\n", Days);
    ok(strcmp(Cert->pCertInfo->SubjectPublicKeyInfo.Algorithm.pszObjId, szOID_RSA_RSA) == 0,
       "Key algorithm %s\n", Cert->pCertInfo->SubjectPublicKeyInfo.Algorithm.pszObjId);
    ok(CertGetPublicKeyLength(X509_ASN_ENCODING, &Cert->pCertInfo->SubjectPublicKeyInfo) == 2048,
       "Key of %lu bits\n", CertGetPublicKeyLength(X509_ASN_ENCODING, &Cert->pCertInfo->SubjectPublicKeyInfo));

    /* Server authentication */
    Extension = CertFindExtension(szOID_ENHANCED_KEY_USAGE, Cert->pCertInfo->cExtension,
                                  Cert->pCertInfo->rgExtension);
    ok(Extension != NULL, "No extended key usage\n");
    if (Extension != NULL &&
        CryptDecodeObjectEx(X509_ASN_ENCODING, X509_ENHANCED_KEY_USAGE, Extension->Value.pbData,
                            Extension->Value.cbData, CRYPT_DECODE_ALLOC_FLAG, NULL, &Usage, &Size))
    {
        ok(Usage->cUsageIdentifier == 1 && strcmp(Usage->rgpszUsageIdentifier[0], szOID_PKIX_KP_SERVER_AUTH) == 0,
           "Extended key usage %lu %s\n", Usage->cUsageIdentifier,
           Usage->cUsageIdentifier ? Usage->rgpszUsageIdentifier[0] : "");
        LocalFree(Usage);
    }

    /* Found again by name in a store, while it is valid and has its key */
    Store = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, NULL);
    ok(Store != NULL, "No memory store\n");
    if (Store != NULL)
    {
        ok(TermSrvTlsFindCertificate(Store, TEST_SUBJECT) == NULL, "Found in an empty store\n");
        ok(CertAddCertificateContextToStore(Store, Cert, CERT_STORE_ADD_ALWAYS, NULL), "Not added\n");
        Found = TermSrvTlsFindCertificate(Store, TEST_SUBJECT);
        ok(Found != NULL, "Not found\n");
        if (Found != NULL)
        {
            ok(CertCompareCertificate(X509_ASN_ENCODING, Found->pCertInfo, Cert->pCertInfo), "Another one found\n");
            CertFreeCertificateContext(Found);
        }
        ok(TermSrvTlsFindCertificate(Store, L"another-name") == NULL, "Found for another name\n");
        CertCloseStore(Store, 0);
    }

    *Out = Cert;
}

static BOOL
ClientSend(SOCKET Socket, const BYTE *Data, ULONG Length)
{
    while (Length > 0)
    {
        INT Sent = send(Socket, (const char *)Data, Length, 0);
        if (Sent <= 0)
            return FALSE;
        Data += Sent;
        Length -= Sent;
    }
    return TRUE;
}

/* A Schannel client: handshake, one encrypted message, read the echo */
static DWORD WINAPI
ClientThread(LPVOID Parameter)
{
    CLIENT *Client = Parameter;
    SCHANNEL_CRED Cred;
    SecBuffer InBuffers[2], OutBuffer, Buffers[4];
    SecBufferDesc InDesc, OutDesc, Desc;
    SECURITY_STATUS Status;
    BYTE In[32768], Out[16384], Message[1024];
    ULONG InLength = 0, Attributes, i;
    BOOL HaveCtxt = FALSE;
    INT Received;
    static const char Text[] = "Client Info";

    ZeroMemory(&Cred, sizeof(Cred));
    Cred.dwVersion = SCHANNEL_CRED_VERSION;
    Cred.dwFlags = SCH_CRED_MANUAL_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS;
    if (AcquireCredentialsHandleW(NULL, (SEC_WCHAR *)UNISP_NAME_W, SECPKG_CRED_OUTBOUND, NULL,
                                  &Cred, NULL, NULL, &Client->Cred, NULL) != SEC_E_OK)
    {
        return 1;
    }

    for (;;)
    {
        InBuffers[0].BufferType = SECBUFFER_TOKEN;
        InBuffers[0].pvBuffer = In;
        InBuffers[0].cbBuffer = InLength;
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

        Status = InitializeSecurityContextW(&Client->Cred, HaveCtxt ? &Client->Ctxt : NULL,
                                            (SEC_WCHAR *)TEST_SUBJECT,
                                            ISC_REQ_CONFIDENTIALITY | ISC_REQ_STREAM |
                                            ISC_REQ_MANUAL_CRED_VALIDATION, 0, 0,
                                            HaveCtxt ? &InDesc : NULL, 0, &Client->Ctxt,
                                            &OutDesc, &Attributes, NULL);
        if (Status != SEC_E_OK && Status != SEC_I_CONTINUE_NEEDED && Status != SEC_E_INCOMPLETE_MESSAGE)
            return 2;
        if (Status != SEC_E_INCOMPLETE_MESSAGE)
        {
            HaveCtxt = TRUE;
            if (OutBuffer.cbBuffer && !ClientSend(Client->Socket, Out, OutBuffer.cbBuffer))
                return 3;
            if (InBuffers[1].BufferType == SECBUFFER_EXTRA)
            {
                MoveMemory(In, In + InLength - InBuffers[1].cbBuffer, InBuffers[1].cbBuffer);
                InLength = InBuffers[1].cbBuffer;
            }
            else
            {
                InLength = 0;
            }
            if (Status == SEC_E_OK)
                break;
        }
        Received = recv(Client->Socket, (char *)In + InLength, sizeof(In) - InLength, 0);
        if (Received <= 0)
            return 4;
        InLength += Received;
    }

    if (QueryContextAttributesW(&Client->Ctxt, SECPKG_ATTR_STREAM_SIZES, &Client->Sizes) != SEC_E_OK)
        return 5;
    Client->Ready = TRUE;

    /* One record carrying the text */
    CopyMemory(Message + Client->Sizes.cbHeader, Text, sizeof(Text) - 1);
    Buffers[0].BufferType = SECBUFFER_STREAM_HEADER;
    Buffers[0].pvBuffer = Message;
    Buffers[0].cbBuffer = Client->Sizes.cbHeader;
    Buffers[1].BufferType = SECBUFFER_DATA;
    Buffers[1].pvBuffer = Message + Client->Sizes.cbHeader;
    Buffers[1].cbBuffer = sizeof(Text) - 1;
    Buffers[2].BufferType = SECBUFFER_STREAM_TRAILER;
    Buffers[2].pvBuffer = Message + Client->Sizes.cbHeader + sizeof(Text) - 1;
    Buffers[2].cbBuffer = Client->Sizes.cbTrailer;
    Buffers[3].BufferType = SECBUFFER_EMPTY;
    Buffers[3].pvBuffer = NULL;
    Buffers[3].cbBuffer = 0;
    Desc.ulVersion = SECBUFFER_VERSION;
    Desc.cBuffers = 4;
    Desc.pBuffers = Buffers;
    if (EncryptMessage(&Client->Ctxt, 0, &Desc, 0) != SEC_E_OK ||
        !ClientSend(Client->Socket, Message, Buffers[0].cbBuffer + Buffers[1].cbBuffer + Buffers[2].cbBuffer))
    {
        return 6;
    }

    /* The server's answer, possibly in pieces */
    for (;;)
    {
        Buffers[0].BufferType = SECBUFFER_DATA;
        Buffers[0].pvBuffer = In;
        Buffers[0].cbBuffer = InLength;
        for (i = 1; i < 4; i++)
        {
            Buffers[i].BufferType = SECBUFFER_EMPTY;
            Buffers[i].pvBuffer = NULL;
            Buffers[i].cbBuffer = 0;
        }
        Status = InLength ? DecryptMessage(&Client->Ctxt, &Desc, 0, NULL) : SEC_E_INCOMPLETE_MESSAGE;
        if (Status == SEC_E_OK)
        {
            for (i = 0; i < 4; i++)
            {
                if (Buffers[i].BufferType == SECBUFFER_DATA &&
                    Client->EchoLength + Buffers[i].cbBuffer <= sizeof(Client->Echo))
                {
                    CopyMemory(Client->Echo + Client->EchoLength, Buffers[i].pvBuffer, Buffers[i].cbBuffer);
                    Client->EchoLength += Buffers[i].cbBuffer;
                }
            }
            InLength = 0;
            for (i = 0; i < 4; i++)
            {
                if (Buffers[i].BufferType == SECBUFFER_EXTRA)
                {
                    MoveMemory(In, (BYTE *)Buffers[i].pvBuffer, Buffers[i].cbBuffer);
                    InLength = Buffers[i].cbBuffer;
                }
            }
            if (Client->EchoLength >= 2 * (sizeof(Text) - 1))
                return 0;
            continue;
        }
        if (Status != SEC_E_INCOMPLETE_MESSAGE)
            return 7;
        Received = recv(Client->Socket, (char *)In + InLength, sizeof(In) - InLength, 0);
        if (Received <= 0)
            return 8;
        InLength += Received;
    }
}

static VOID
TestStream(PCCERT_CONTEXT Cert)
{
    static TERMSRV_TLS Tls;
    static CLIENT Client;
    SOCKADDR_IN Address;
    SOCKET Listener, Server;
    INT Length = sizeof(Address), Received, Total;
    u_long NonBlocking = 1;
    HANDLE Thread;
    DWORD ExitCode = 0xdead;
    UCHAR Buffer[64];
    static const char Text[] = "Client Info";
    char Echo[2 * sizeof(Text)];

    ZeroMemory(&Client, sizeof(Client));
    Listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ZeroMemory(&Address, sizeof(Address));
    Address.sin_family = AF_INET;
    Address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (Listener == INVALID_SOCKET ||
        bind(Listener, (SOCKADDR *)&Address, sizeof(Address)) != 0 ||
        listen(Listener, 1) != 0 ||
        getsockname(Listener, (SOCKADDR *)&Address, &Length) != 0)
    {
        skip("No loopback socket (%d)\n", WSAGetLastError());
        if (Listener != INVALID_SOCKET)
            closesocket(Listener);
        return;
    }

    Client.Socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    ok(connect(Client.Socket, (SOCKADDR *)&Address, sizeof(Address)) == 0, "connect failed\n");
    Server = accept(Listener, NULL, NULL);
    closesocket(Listener);
    ok(Server != INVALID_SOCKET, "accept failed\n");
    ioctlsocket(Server, FIONBIO, &NonBlocking);

    Thread = CreateThread(NULL, 0, ClientThread, &Client, 0, NULL);
    ok(TermSrvTlsAccept(&Tls, Cert, FALSE, Server, NULL, 20000), "TermSrvTlsAccept failed\n");
    ok(Tls.Established, "Not established\n");

    if (Tls.Established)
    {
        /* The client's record, read in small pieces */
        Total = 0;
        while (Total < (INT)sizeof(Text) - 1)
        {
            Received = TermSrvTlsReceive(&Tls, Server, Buffer + Total, 4);
            if (Received == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK)
            {
                Sleep(10);
                continue;
            }
            ok(Received > 0 && Received <= 4, "TermSrvTlsReceive returned %d\n", Received);
            if (Received <= 0)
                break;
            Total += Received;
            if (Total < (INT)sizeof(Text) - 1)
                ok(TermSrvTlsPending(&Tls), "Rest of the record not pending after %d bytes\n", Total);
        }
        ok(Total == sizeof(Text) - 1 && memcmp(Buffer, Text, Total) == 0, "Received '%.*s'\n", Total, Buffer);
        ok(!TermSrvTlsPending(&Tls), "Data pending after the record\n");

        /* Echo it twice, in two records */
        ok(TermSrvTlsSend(&Tls, Server, (const UCHAR *)Text, sizeof(Text) - 1), "TermSrvTlsSend failed\n");
        ok(TermSrvTlsSend(&Tls, Server, (const UCHAR *)Text, sizeof(Text) - 1), "TermSrvTlsSend failed\n");
    }

    if (Thread != NULL)
    {
        ok(WaitForSingleObject(Thread, 20000) == WAIT_OBJECT_0, "Client hangs\n");
        GetExitCodeThread(Thread, &ExitCode);
        CloseHandle(Thread);
    }
    ok(ExitCode == 0, "Client failed at step %lu\n", ExitCode);
    memcpy(Echo, Text, sizeof(Text) - 1);
    memcpy(Echo + sizeof(Text) - 1, Text, sizeof(Text) - 1);
    ok(Client.EchoLength == 2 * (sizeof(Text) - 1) && memcmp(Client.Echo, Echo, Client.EchoLength) == 0,
       "Client read %lu bytes back\n", Client.EchoLength);

    /* The client is gone: the stream ends */
    if (Client.Ready)
        DeleteSecurityContext(&Client.Ctxt);
    FreeCredentialsHandle(&Client.Cred);
    closesocket(Client.Socket);
    if (Tls.Established)
    {
        Sleep(200);
        Received = TermSrvTlsReceive(&Tls, Server, Buffer, sizeof(Buffer));
        ok(Received == 0 || (Received == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK),
           "Read %d after the client closed\n", Received);
    }
    TermSrvTlsClose(&Tls);
    closesocket(Server);
}

START_TEST(RdpTls)
{
    PCCERT_CONTEXT Cert;
    HCRYPTPROV Prov;
    WSADATA Data;

    WSAStartup(MAKEWORD(2, 2), &Data);
    TestCertificate(&Cert);
    if (Cert != NULL)
    {
        TestStream(Cert);
        CertFreeCertificateContext(Cert);
    }
    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_DELETEKEYSET);
    WSACleanup();
}
