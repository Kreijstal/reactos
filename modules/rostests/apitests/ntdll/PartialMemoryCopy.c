/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test memory copies that end at a page without access
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"

static void TestCopy(SIZE_T Before, SIZE_T Size)
{
    PUCHAR Good, Bad;
    SIZE_T Copied;
    NTSTATUS Status;
    DWORD OldProtect;

    /* The second part of the bad buffer can't be used */
    Good = VirtualAlloc(NULL, 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    Bad = VirtualAlloc(NULL, 0x40000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(Good != NULL && Bad != NULL, "No memory\n");
    if (!Good || !Bad)
        return;
    FillMemory(Good, 0x40000, 0x55);
    ok(VirtualProtect(Bad + 0x20000, 0x20000, PAGE_NOACCESS, &OldProtect), "VirtualProtect failed\n");

    /* Copy to it. The kernel may look at the whole buffer before it copies. */
    Copied = 0xdeadbeef;
    Status = NtWriteVirtualMemory(NtCurrentProcess(), Bad + 0x20000 - Before, Good, Size, &Copied);
    ok((Status == STATUS_PARTIAL_COPY && Copied == Before) || (Status == STATUS_ACCESS_VIOLATION && Copied == 0),
       "%Ix/%Ix: write to bad: status 0x%lx, %Ix bytes\n", Before, Size, Status, Copied);
    if (Copied)
        ok(Bad[0x20000 - Before] == 0x55 && Bad[0x1FFFF] == 0x55, "%Ix/%Ix: not copied\n", Before, Size);

    Copied = 0xdeadbeef;
    Status = NtReadVirtualMemory(NtCurrentProcess(), Good, Bad + 0x20000 - Before, Size, &Copied);
    ok((Status == STATUS_PARTIAL_COPY && Copied == Before) || (Status == STATUS_ACCESS_VIOLATION && Copied == 0),
       "%Ix/%Ix: read to bad: status 0x%lx, %Ix bytes\n", Before, Size, Status, Copied);

    /* Copy from it. How much gets copied depends on the size. */
    Copied = 0xdeadbeef;
    Status = NtWriteVirtualMemory(NtCurrentProcess(), Good, Bad + 0x20000 - Before, Size, &Copied);
    ok(Status == STATUS_PARTIAL_COPY, "%Ix/%Ix: write from bad: status 0x%lx\n", Before, Size, Status);
    ok(Copied <= Before, "%Ix/%Ix: write from bad: %Ix bytes\n", Before, Size, Copied);

    Copied = 0xdeadbeef;
    Status = NtReadVirtualMemory(NtCurrentProcess(), Bad + 0x20000 - Before, Good, Size, &Copied);
    ok(Status == STATUS_PARTIAL_COPY, "%Ix/%Ix: read from bad: status 0x%lx\n", Before, Size, Status);
    ok(Copied <= Before, "%Ix/%Ix: read from bad: %Ix bytes\n", Before, Size, Copied);

    VirtualFree(Good, 0, MEM_RELEASE);
    VirtualFree(Bad, 0, MEM_RELEASE);
}

START_TEST(PartialMemoryCopy)
{
    /* Small and large copies take different ways */
    TestCopy(0, 0x100);
    TestCopy(0x80, 0x100);
    TestCopy(0, 0x4000);
    TestCopy(0x2000, 0x4000);
    TestCopy(0x18000, 0x30000);
}
