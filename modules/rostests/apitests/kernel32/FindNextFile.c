/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that FindNextFile returns every file of a large folder
 * COPYRIGHT:   Copyright 2027 ReactOS Team
 */

#include "precomp.h"

#define FILE_COUNT 400

/*
 * FindNextFile reads the folder in pieces of 16 KB. Every entry takes HeaderSize
 * bytes and the name, rounded up to 8. The first entry, ".", is read on its own, ".."
 * and the files follow. The lengths are chosen so that an entry ends exactly
 * where the piece ends.
 */
static void TestFolder(FINDEX_INFO_LEVELS Level, ULONG HeaderSize, ULONG FirstLength, ULONG Length)
{
    static BOOLEAN Seen[FILE_COUNT];
    WCHAR Folder[MAX_PATH], Path[MAX_PATH], Name[64];
    WIN32_FIND_DATAW Data;
    HANDLE Handle;
    ULONG i, Created = 0, Found = 0, Missing = 0, Index, Used;

    /* Check the arithmetic above */
    Used = (HeaderSize + 2 * sizeof(WCHAR) + 7) & ~7;
    Used += (HeaderSize + FirstLength * sizeof(WCHAR) + 7) & ~7;
    ok((HeaderSize + Length * sizeof(WCHAR)) % 8 == 0 &&
       (0x4000 - Used) % (HeaderSize + Length * sizeof(WCHAR)) == 0,
       "Level %d: no entry ends at the end of the buffer\n", Level);

    GetTempPathW(_countof(Path), Path);
    _snwprintf(Folder, _countof(Folder), L"%lsfnf%lu", Path, GetCurrentProcessId());
    Folder[_countof(Folder) - 1] = UNICODE_NULL;
    if (!CreateDirectoryW(Folder, NULL))
    {
        skip("Cannot create a folder: %lu\n", GetLastError());
        return;
    }

    for (i = 0; i < FILE_COUNT; i++)
    {
        ULONG Filler = (i == 0 ? FirstLength : Length) - 4;

        /* The number, then the letter x up to the wanted length */
        _snwprintf(Name, _countof(Name), L"%04lu%.*ls", i, (int)Filler, L"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
        _snwprintf(Path, _countof(Path), L"%ls\\%ls", Folder, Name);
        Handle = CreateFileW(Path, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
        if (Handle == INVALID_HANDLE_VALUE)
            break;
        CloseHandle(Handle);
        Created++;
    }
    ok(Created == FILE_COUNT, "Level %d: created only %lu files, error %lu\n", Level, Created, GetLastError());

    memset(Seen, 0, sizeof(Seen));
    _snwprintf(Path, _countof(Path), L"%ls\\*", Folder);
    Handle = FindFirstFileExW(Path, Level, &Data, FindExSearchNameMatch, NULL, 0);
    if (Handle == INVALID_HANDLE_VALUE)
    {
        /* FindExInfoBasic came with Windows 7 */
        if (Level != FindExInfoStandard && GetLastError() == ERROR_INVALID_PARAMETER)
            skip("Level %d is not supported\n", Level);
        else
            ok(FALSE, "Level %d: FindFirstFileExW failed with %lu\n", Level, GetLastError());
    }
    else
    {
        do
        {
            if (Data.cFileName[0] == L'.')
                continue;
            Index = wcstoul(Data.cFileName, NULL, 10);
            ok(Index < Created, "Level %d: unexpected file %ls\n", Level, Data.cFileName);
            if (Index < Created)
            {
                ok(!Seen[Index], "Level %d: %ls came twice\n", Level, Data.cFileName);
                Seen[Index] = TRUE;
            }
            Found++;
        } while (FindNextFileW(Handle, &Data));
        ok(GetLastError() == ERROR_NO_MORE_FILES, "Level %d: error %lu\n", Level, GetLastError());
        FindClose(Handle);

        for (i = 0; i < Created; i++)
        {
            if (!Seen[i])
            {
                trace("Level %d: file %lu is missing\n", Level, i);
                Missing++;
            }
        }
        ok(Missing == 0, "Level %d: %lu of %lu files are missing\n", Level, Missing, Created);
        ok(Found == Created, "Level %d: found %lu of %lu files\n", Level, Found, Created);
    }

    for (i = 0; i < Created; i++)
    {
        ULONG Filler = (i == 0 ? FirstLength : Length) - 4;

        _snwprintf(Path, _countof(Path), L"%ls\\%04lu%.*ls", Folder, i, (int)Filler, L"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx");
        DeleteFileW(Path);
    }
    ok(RemoveDirectoryW(Folder), "Level %d: cannot remove the folder, error %lu\n", Level, GetLastError());
}

START_TEST(FindNextFile)
{
    /* FILE_BOTH_DIR_INFORMATION: 104 + 152 + 126 * 128 = 16384 */
    TestFolder(FindExInfoStandard, 94, 29, 17);

    /* FILE_FULL_DIR_INFORMATION: 72 + 88 + 156 * 104 = 16384 */
    TestFolder((FINDEX_INFO_LEVELS)1, 68, 10, 18);
}
