/*
 * PROJECT:     ReactOS kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test closing sections whose own data was paged out
 */

#include <kmt_test.h>

/* Enough of them that the system working set is above its minimum */
#define SECTION_COUNT 4096
#define SECTION_SIZE (4 * 1024 * 1024)
#define STEP_SIZE (4 * 1024 * 1024)

/*
 * What describes a section is in paged pool. Nobody touches it while the
 * section is just open, so it is paged out when memory gets short, and the
 * last close has to bring it back.
 */
START_TEST(MmDeleteSection)
{
    static HANDLE Sections[SECTION_COUNT];
    MEMORYSTATUSEX Memory;
    ULONGLONG Size, Offset;
    ULONG i, Created = 0, Closed = 0;
    PUCHAR Base;

    Memory.dwLength = sizeof(Memory);
    ok(GlobalMemoryStatusEx(&Memory), "GlobalMemoryStatusEx failed\n");
    Size = (Memory.ullTotalPhys + Memory.ullTotalPhys / 4) & ~0xFFFFFULL;
    if (skip(Size <= 5ULL * 1024 * 1024 * 1024 && Size < MAXULONG_PTR / 4, "Too much memory\n") ||
        skip(Memory.ullAvailPageFile > Size + Size / 4, "The page file is too small\n"))
    {
        return;
    }

    /* With this size the data of each has pages of its own */
    for (i = 0; i < SECTION_COUNT; i++)
    {
        Sections[i] = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE | SEC_RESERVE, 0, SECTION_SIZE, NULL);
        if (Sections[i] != NULL)
            Created++;
    }
    ok(Created == SECTION_COUNT, "Only %lu sections created\n", Created);

    /* Use more memory than there is. In a severe shortage the pager only takes
     * from those that use most, so go slowly and leave it time to get to the
     * pages that nobody uses. */
    Base = VirtualAlloc(NULL, (SIZE_T)Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    ok(Base != NULL, "VirtualAlloc failed: %lu\n", GetLastError());
    if (Base != NULL)
    {
        for (Offset = 0; Offset < Size; Offset += PAGE_SIZE)
        {
            Base[Offset] = 1;
            if (Offset % STEP_SIZE == 0)
                Sleep(20);
        }
        VirtualFree(Base, 0, MEM_RELEASE);
    }

    for (i = 0; i < SECTION_COUNT; i++)
    {
        if (Sections[i] != NULL && CloseHandle(Sections[i]))
            Closed++;
    }
    ok(Closed == Created, "%lu of %lu sections closed\n", Closed, Created);
}
