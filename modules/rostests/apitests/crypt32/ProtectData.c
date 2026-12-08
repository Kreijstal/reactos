/*
 * PROJECT:     ReactOS api tests
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Test for CryptProtectData scopes
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <windef.h>
#include <winbase.h>
#include <wincrypt.h>

static const BYTE Secret[] = "machine scope secret";
static BYTE EntropyBytes[] = "ProtectData entropy";

/*
 * CryptProtectData(Secret, L"machine", Entropy, CRYPTPROTECT_LOCAL_MACHINE)
 * as produced by ReactOS crypt32, made by LocalSystem.
 * A machine-scope blob opens for every account on the machine, so its key
 * must not depend on who is asking, nor on an LSA name lookup (a service
 * reading its data early in boot runs before LSA answers).
 */
static const BYTE MachineBlob[] =
{
    0x01, 0x00, 0x00, 0x00, 0x57, 0x69, 0x6e, 0x65, 0x20, 0x43, 0x72, 0x79,
    0x70, 0x74, 0x33, 0x32, 0x20, 0x6f, 0x6b, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x57, 0x69, 0x6e, 0x65, 0x20, 0x43, 0x72, 0x79, 0x70, 0x74, 0x33, 0x32,
    0x20, 0x6c, 0x6d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
    0x6d, 0x00, 0x61, 0x00, 0x63, 0x00, 0x68, 0x00, 0x69, 0x00, 0x6e, 0x00,
    0x65, 0x00, 0x00, 0x00, 0x03, 0x66, 0x00, 0x00, 0xa8, 0x00, 0x00, 0x00,
    0x10, 0x00, 0x00, 0x00, 0x57, 0x69, 0x6e, 0x65, 0x20, 0x43, 0x72, 0x79,
    0x70, 0x74, 0x33, 0x32, 0x20, 0x6f, 0x6b, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x04, 0x80, 0x00, 0x00, 0xa0, 0x00, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
    0xb3, 0xa8, 0xd6, 0x37, 0x27, 0xf5, 0xc7, 0x23, 0x63, 0x5f, 0x54, 0x11,
    0xec, 0xd2, 0xc7, 0x8f, 0x18, 0x00, 0x00, 0x00, 0x8f, 0xdf, 0x30, 0xbf,
    0x9e, 0xb2, 0x89, 0x96, 0x8c, 0xe2, 0x5e, 0xd9, 0xb4, 0x6a, 0xa3, 0x84,
    0x73, 0xbe, 0xad, 0x50, 0x71, 0xe7, 0xa4, 0x31, 0x14, 0x00, 0x00, 0x00,
    0xe5, 0xd0, 0xba, 0x05, 0x1f, 0x2d, 0x39, 0x52, 0x8c, 0x24, 0x24, 0xae,
    0x84, 0x61, 0x92, 0x5c, 0x80, 0x9a, 0x51, 0xc8
};

static void
TestRoundTrip(DWORD Flags, PCWSTR Description)
{
    DATA_BLOB In, Entropy, Protected, Plain;
    LPWSTR Descr = NULL;
    BOOL Ok;

    In.pbData = (BYTE *)Secret;
    In.cbData = sizeof(Secret);
    Entropy.pbData = EntropyBytes;
    Entropy.cbData = sizeof(EntropyBytes) - 1;

    Ok = CryptProtectData(&In, Description, &Entropy, NULL, NULL,
                          Flags | CRYPTPROTECT_UI_FORBIDDEN, &Protected);
    ok(Ok, "%S: CryptProtectData failed: %lu\n", Description, GetLastError());
    if (!Ok)
        return;

    Ok = CryptUnprotectData(&Protected, &Descr, &Entropy, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &Plain);
    ok(Ok, "%S: CryptUnprotectData failed: %lu\n", Description, GetLastError());
    if (Ok)
    {
        ok(Plain.cbData == sizeof(Secret) && !memcmp(Plain.pbData, Secret, sizeof(Secret)),
           "%S: decrypted to different data\n", Description);
        ok(Descr != NULL && !wcscmp(Descr, Description), "%S: description %S\n",
           Description, Descr);
        LocalFree(Plain.pbData);
        LocalFree(Descr);
    }

    /* The wrong entropy fails. */
    Entropy.cbData--;
    Ok = CryptUnprotectData(&Protected, NULL, &Entropy, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &Plain);
    ok(!Ok, "%S: CryptUnprotectData with the wrong entropy succeeded\n", Description);
    if (Ok)
        LocalFree(Plain.pbData);

    LocalFree(Protected.pbData);
}

START_TEST(ProtectData)
{
    DATA_BLOB In, Entropy, Plain;
    BOOL Ok;

    TestRoundTrip(0, L"user");
    TestRoundTrip(CRYPTPROTECT_LOCAL_MACHINE, L"machine");

    /* The blob format is ReactOS's own; Windows cannot read it. */
    if (!is_reactos())
    {
        skip("ReactOS blob format\n");
        return;
    }

    In.pbData = (BYTE *)MachineBlob;
    In.cbData = sizeof(MachineBlob);
    Entropy.pbData = EntropyBytes;
    Entropy.cbData = sizeof(EntropyBytes) - 1;
    Ok = CryptUnprotectData(&In, NULL, &Entropy, NULL, NULL,
                            CRYPTPROTECT_UI_FORBIDDEN, &Plain);
    ok(Ok, "CryptUnprotectData of another account's machine blob failed: %lu\n",
       GetLastError());
    if (Ok)
    {
        ok(Plain.cbData == sizeof(Secret) && !memcmp(Plain.pbData, Secret, sizeof(Secret)),
           "machine blob decrypted to different data\n");
        LocalFree(Plain.pbData);
    }
}
