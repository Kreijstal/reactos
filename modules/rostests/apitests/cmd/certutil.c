/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for certutil.exe -hashfile
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include "precomp.h"
#include <stdio.h>
#include <string.h>
#include <strsafe.h>

static CHAR s_Output[16 * 1024];

/* Run "certutil.exe <Args>", capture stdout+stderr into s_Output, return the exit code */
static DWORD
RunCertUtil(PCWSTR Args, PCWSTR OutPath)
{
    WCHAR CmdLine[MAX_PATH * 3];
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE hOut;
    DWORD Code = 0xDEAD, Read = 0;

    s_Output[0] = 0;
    hOut = CreateFileW(OutPath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
    if (hOut == INVALID_HANDLE_VALUE)
    {
        ok(0, "Cannot create output file: %lu\n", GetLastError());
        return Code;
    }

    StringCchPrintfW(CmdLine, ARRAYSIZE(CmdLine), L"certutil.exe %s", Args);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hOut;
    si.hStdError = hOut;

    if (!CreateProcessW(NULL, CmdLine, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        ok(0, "CreateProcess(%S) failed: %lu\n", CmdLine, GetLastError());
        CloseHandle(hOut);
        DeleteFileW(OutPath);
        return Code;
    }
    ok(WaitForSingleObject(pi.hProcess, 60 * 1000) == WAIT_OBJECT_0, "certutil %S timed out\n", Args);
    GetExitCodeProcess(pi.hProcess, &Code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    SetFilePointer(hOut, 0, NULL, FILE_BEGIN);
    ReadFile(hOut, s_Output, sizeof(s_Output) - 1, &Read, NULL);
    s_Output[Read] = 0;
    CloseHandle(hOut);
    DeleteFileW(OutPath);
    return Code;
}

/* Lower-case the output and drop blanks, so "A9 99 3E" (older Windows) and
 * "a9993e" (newer Windows) both compare against one digest string */
static void
Squeeze(PSTR psz)
{
    PSTR d = psz;
    for (; *psz; ++psz)
    {
        if (*psz == ' ')
            continue;
        *d++ = (*psz >= 'A' && *psz <= 'Z') ? (*psz - 'A' + 'a') : *psz;
    }
    *d = 0;
}

START_TEST(certutil)
{
    WCHAR TempDir[MAX_PATH], DataPath[MAX_PATH], OutPath[MAX_PATH], Args[MAX_PATH * 2];
    HANDLE h;
    DWORD Written, Code;

    GetTempPathW(ARRAYSIZE(TempDir), TempDir);
    StringCchPrintfW(DataPath, ARRAYSIZE(DataPath), L"%scertutil_apitest.bin", TempDir);
    StringCchPrintfW(OutPath, ARRAYSIZE(OutPath), L"%scertutil_apitest.out", TempDir);

    h = CreateFileW(DataPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    ok(h != INVALID_HANDLE_VALUE, "Cannot create %S: %lu\n", DataPath, GetLastError());
    if (h == INVALID_HANDLE_VALUE)
        return;
    WriteFile(h, "abc", 3, &Written, NULL);
    CloseHandle(h);

    /* Default algorithm is SHA1; FIPS 180 test vector SHA1("abc") */
    StringCchPrintfW(Args, ARRAYSIZE(Args), L"-hashfile \"%s\"", DataPath);
    Code = RunCertUtil(Args, OutPath);
    ok(Code == 0, "certutil -hashfile exit code %lu, output: %s\n", Code, s_Output);
    Squeeze(s_Output);
    ok(strstr(s_Output, "a9993e364706816aba3e25717850c26c9cd0d89d") != NULL,
       "SHA1 digest missing from output: %s\n", s_Output);

    DeleteFileW(DataPath);
}
