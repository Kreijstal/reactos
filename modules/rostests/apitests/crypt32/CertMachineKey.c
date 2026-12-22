/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Tests for the private key of a certificate in a machine key set
 * COPYRIGHT:   Copyright 2026 Kreijstal
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <wincrypt.h>
#include <winerror.h>

#define TEST_CONTAINER L"crypt32_apitest_machine_key"

/* CRYPT_KEY_PROV_INFO.dwFlags CRYPT_MACHINE_KEYSET: the key is in the
 * machine's key sets, and only there. */
START_TEST(CertMachineKey)
{
    CRYPT_KEY_PROV_INFO KeyProvInfo;
    CERT_NAME_BLOB Subject;
    PCCERT_CONTEXT Cert;
    HCRYPTPROV Prov, KeyProv;
    HCRYPTKEY Key;
    DWORD KeySpec;
    BOOL Free;
    BYTE Name[128];

    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL,
                         CRYPT_MACHINE_KEYSET | CRYPT_DELETEKEYSET);
    if (!CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL,
                              CRYPT_MACHINE_KEYSET | CRYPT_NEWKEYSET))
    {
        skip("Cannot create a machine key set (%lu)\n", GetLastError());
        return;
    }
    ok(CryptGenKey(Prov, AT_KEYEXCHANGE, 1024 << 16, &Key), "CryptGenKey failed (%lu)\n", GetLastError());
    CryptDestroyKey(Key);

    Subject.pbData = Name;
    Subject.cbData = sizeof(Name);
    ok(CertStrToNameW(X509_ASN_ENCODING, L"CN=machine key", CERT_X500_NAME_STR, NULL,
                      Name, &Subject.cbData, NULL), "CertStrToNameW failed\n");
    ZeroMemory(&KeyProvInfo, sizeof(KeyProvInfo));
    KeyProvInfo.pwszContainerName = TEST_CONTAINER;
    KeyProvInfo.pwszProvName = MS_ENHANCED_PROV_W;
    KeyProvInfo.dwProvType = PROV_RSA_FULL;
    KeyProvInfo.dwFlags = CRYPT_MACHINE_KEYSET;
    KeyProvInfo.dwKeySpec = AT_KEYEXCHANGE;
    Cert = CertCreateSelfSignCertificate(Prov, &Subject, 0, &KeyProvInfo, NULL, NULL, NULL, NULL);
    ok(Cert != NULL, "CertCreateSelfSignCertificate failed (%lu)\n", GetLastError());
    CryptReleaseContext(Prov, 0);

    if (Cert != NULL)
    {
        KeyProv = 0;
        KeySpec = 0;
        ok(CryptAcquireCertificatePrivateKey(Cert, 0, NULL, &KeyProv, &KeySpec, &Free),
           "No private key (0x%lx)\n", GetLastError());
        ok(KeySpec == AT_KEYEXCHANGE, "KeySpec %lu\n", KeySpec);
        if (KeyProv != 0)
        {
            ok(CryptGetUserKey(KeyProv, AT_KEYEXCHANGE, &Key), "Not the machine key (%lu)\n", GetLastError());
            if (Key)
                CryptDestroyKey(Key);
            if (Free)
                CryptReleaseContext(KeyProv, 0);
        }

        KeyProv = 0;
        ok(CryptAcquireCertificatePrivateKey(Cert, CRYPT_ACQUIRE_SILENT_FLAG, NULL, &KeyProv, &KeySpec, &Free),
           "No private key silently (0x%lx)\n", GetLastError());
        if (KeyProv != 0 && Free)
            CryptReleaseContext(KeyProv, 0);
        CertFreeCertificateContext(Cert);
    }

    CryptAcquireContextW(&Prov, TEST_CONTAINER, MS_ENHANCED_PROV_W, PROV_RSA_FULL,
                         CRYPT_MACHINE_KEYSET | CRYPT_DELETEKEYSET);
}
