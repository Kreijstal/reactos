/*
 * PROJECT:     ReactOS certutil
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     CertUtil hashfile implementation
 * COPYRIGHT:   Copyright 2020 Mark Jansen (mark.jansen@reactos.org)
 */

#include "precomp.h"
#include <wincrypt.h>
#include <stdlib.h>


static const struct
{
    LPCWSTR Name;
    ALG_ID AlgId;
} HashAlgorithms[] = {
    { L"MD2", CALG_MD2 },
    { L"MD4", CALG_MD4 },
    { L"MD5", CALG_MD5 },
    { L"SHA1", CALG_SHA1 },
    { L"SHA256", CALG_SHA_256 },
    { L"SHA384", CALG_SHA_384 },
    { L"SHA512", CALG_SHA_512 },
};

BOOL hash_file(LPCWSTR Filename, LPCWSTR Algorithm)
{
    HCRYPTPROV hProv;
    BOOL bSuccess = FALSE;
    size_t Alg = 3; /* SHA1 when no algorithm is given */

    if (Algorithm)
    {
        for (Alg = 0; Alg < RTL_NUMBER_OF(HashAlgorithms); ++Alg)
        {
            if (!_wcsicmp(HashAlgorithms[Alg].Name, Algorithm))
                break;
        }

        if (Alg == RTL_NUMBER_OF(HashAlgorithms))
        {
            ConPrintf(StdOut, L"CertUtil: -hashfile command FAILED: 0x%08x (NTE_BAD_ALGID)\n", NTE_BAD_ALGID);
            ConPrintf(StdOut, L"CertUtil: Invalid algorithm specified.\n");
            return bSuccess;
        }
    }

    HANDLE hFile = CreateFileW(Filename, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);

    if (hFile == INVALID_HANDLE_VALUE)
    {
        ConPrintf(StdOut, L"CertUtil: -hashfile command failed: %d\n", GetLastError());
        return bSuccess;
    }

    /* The AES provider has the SHA-2 hashes too */
    if (CryptAcquireContextW(&hProv, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT))
    {
        HCRYPTHASH hHash;

        if (CryptCreateHash(hProv, HashAlgorithms[Alg].AlgId, 0, 0, &hHash))
        {
            BYTE Buffer[2048];
            DWORD cbRead;

            while ((bSuccess = ReadFile(hFile, Buffer, sizeof(Buffer), &cbRead, NULL)))
            {
                if (cbRead == 0)
                    break;

                if (!CryptHashData(hHash, Buffer, cbRead, 0))
                {
                    bSuccess = FALSE;
                    ConPrintf(StdOut, L"CertUtil: -hashfile command failed to hash: %d\n", GetLastError());
                    break;
                }
            }

            if (bSuccess)
            {
                BYTE rgbHash[64];
                DWORD cbHash = sizeof(rgbHash), n;

                if (CryptGetHashParam(hHash, HP_HASHVAL, rgbHash, &cbHash, 0))
                {
                    ConPrintf(StdOut, L"%s hash of %s:\n", HashAlgorithms[Alg].Name, Filename);
                    for (n = 0; n < cbHash; ++n)
                    {
                        ConPrintf(StdOut, L"%02x", rgbHash[n]);
                    }
                    ConPuts(StdOut, L"\n");
                }
                else
                {
                    ConPrintf(StdOut, L"CertUtil: -hashfile command failed to extract hash: %d\n", GetLastError());
                    bSuccess = FALSE;
                }
            }

            CryptDestroyHash(hHash);
        }
        else
        {
            ConPrintf(StdOut, L"CertUtil: -hashfile command no algorithm: %d\n", GetLastError());
        }

        CryptReleaseContext(hProv, 0);
    }
    else
    {
        ConPrintf(StdOut, L"CertUtil: -hashfile command no context: %d\n", GetLastError());
    }

    CloseHandle(hFile);
    return bSuccess;
}
