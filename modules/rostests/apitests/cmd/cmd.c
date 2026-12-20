/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1+ (https://spdx.org/licenses/LGPL-2.1+)
 * PURPOSE:     Test for cmd.exe
 * COPYRIGHT:   Copyright 2019 Katayama Hirofumi MZ <katayama.hirofumi.mz@gmail.com>
 */

#include "precomp.h"

#define TIMEOUT 3000

typedef struct TEST_ENTRY
{
    INT line;
    DWORD dwExitCode;
    const char *cmdline;
    BOOL bStdOutput;
    BOOL bStdError;
    const char *OutputContains;
    const char *ErrorContains;
    const char *OutputNotContains;
    const char *ErrorNotContains;
} TEST_ENTRY;

#define TRISTATE 2

static const TEST_ENTRY s_exit_entries[] =
{
    { __LINE__, 0,      "cmd /c exit" },
    { __LINE__, 0,      "cmd /c exit 0" },
    { __LINE__, 0,      "cmd /c exit \"\"" },
    { __LINE__, 0,      "cmd /c exit ABC" },
    { __LINE__, 0,      "cmd /c exit \"ABC" },
    { __LINE__, 0,      "cmd /c exit \"ABC\"" },
    { __LINE__, 1234,   "cmd /c exit 1234" },
};

static const TEST_ENTRY s_echo_entries[] =
{
//    { __LINE__, 0,      "cmd /c echo", TRUE, FALSE, NULL, "ECHO" },
    { __LINE__, 0,      "cmd /c echo.", TRUE, FALSE, "\r\n" },
    { __LINE__, 0,      "cmd /c echo ABC", TRUE, FALSE, "ABC\r\n" },
};

static const TEST_ENTRY s_cd_entries[] =
{
    { __LINE__, 0,      "cmd /c cd \"C:\\ " },
    { __LINE__, 0,      "cmd /c cd C:/" },
    { __LINE__, 0,      "cmd /c cd \"\"", TRUE, FALSE },
    { __LINE__, 0,      "cmd /c cd", TRUE, FALSE },
    { __LINE__, 1234,   "cmd /c cd C:\\Program Files && exit 1234" },
    { __LINE__, 1234,   "cmd /c cd \"C:\\ \" && exit 1234" },
    { __LINE__, 1234,   "cmd /c cd \"C:\\Program Files\" && exit 1234" },
    { __LINE__, 1234,   "cmd /c cd \"\" && exit 1234", TRUE, FALSE },
    { __LINE__, 1234,   "cmd /c cd \\ && exit 1234" },
};

static const TEST_ENTRY s_pushd_entries[] =
{
    { __LINE__, 0,      "cmd /c pushd C:\\ " },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"" },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\ \" " },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\"\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\ \"\"\"\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\" },
    { __LINE__, 0,      "cmd /c pushd C:\\\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd C:\\\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\"\" " },
    { __LINE__, 0,      "cmd /c pushd C:\\\"\"\"\" " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \" " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\" " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\"\" " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\ \"\"\"\" " },
    { __LINE__, 0,      "cmd /c pushd \"C:\\" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\\"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\\"\"\"\"" },
    { __LINE__, 0,      "cmd /c pushd \"C:\\\"" },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ ", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ \"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ \"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ \"\"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ \"\"\"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\ ", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\ \"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\ \"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\ \"\"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\ \"\"\"\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"\" C:\\\"", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c popd ABC" },
    { __LINE__, 1,      "cmd /c popd \" " },
    { __LINE__, 1,      "cmd /c popd \"\"" },
    { __LINE__, 1,      "cmd /c popd" },
    { __LINE__, 1,      "cmd /c pushd ABC", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd C:/Program Files && popd && exit 1234", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd C:\\ C:\\ && popd && exit 1234", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd C:\\Invalid Directory && exit 1234", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd C:\\Invalid Directory && popd && exit 1234", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \" C:\\ ", FALSE, TRUE },
    { __LINE__, 1,      "cmd /c pushd \"C:\\ C:\\\" && popd && exit 1234", FALSE, TRUE },
    { __LINE__, 1234,   "cmd /c pushd && exit 1234 " },
    { __LINE__, 1234,   "cmd /c pushd C:\\ && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd C:\\ \"\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd C:\\Program Files && popd && exit 1234" },
//    { __LINE__, 1234,   "cmd /c pushd \"C:/Program Files/\" && popd && exit 1234" },
//    { __LINE__, 1234,   "cmd /c pushd \"C:/Program Files\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\ \" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\ \"\"\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\ \"\"\"\"\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\Program Files\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\Program Files\\\" && popd && exit 1234" },
    { __LINE__, 1234,   "cmd /c pushd \"C:\\\" && popd && exit 1234" },
};

static const TEST_ENTRY s_attrib_entries[] =
{
    /* invalid-path.txt */
    { __LINE__, 0,      "attrib invalid-path.txt", TRUE, FALSE },
    { __LINE__, 0,      "attrib +H invalid-path.txt", TRUE, FALSE },
    { __LINE__, 0,      "attrib -H invalid-path.txt", TRUE, FALSE },

    /* attr-test.txt */
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },
    { __LINE__, 0,      "cmd /c copy NUL attr-test.txt ", TRUE, FALSE },
    { __LINE__, 0,      "attrib attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib -H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-te*.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib -H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },

    /* /S attr-test.txt */
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },
    { __LINE__, 0,      "cmd /c copy NUL attr-test.txt ", TRUE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-te*.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H", TRISTATE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H", TRISTATE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },

    /* /S /D attr-test.txt */
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },
    { __LINE__, 0,      "cmd /c copy NUL attr-test.txt ", TRUE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-te*.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-te*.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-te*.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt attrib -H attr-test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-test.txt del /Q attr-test.txt" },

    /* attr-dir, attr-dir/test.txt */
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir/test.txt attrib -H attr-dir/test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-dir/test.txt del /Q attr-dir/test.txt" },
    { __LINE__, 1,      "cmd /c copy NUL attr-dir/test.txt ", TRUE, FALSE },
    { __LINE__, 0,      "attrib attr-dir/test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-dir/test.txt", TRUE, FALSE },
    { __LINE__, 0,      "attrib attr-dir/test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-dir/test.txt", TRUE, FALSE, "test.txt" },
    { __LINE__, 0,      "attrib attr-dir/test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-dir", FALSE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib attr-dir", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib attr-dir/test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-dir", FALSE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib attr-dir", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir/test.txt attrib -H attr-dir/test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-dir/test.txt del /Q attr-dir/test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },

    /* attr-dir, attr-dir\\dir1 */
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-dir", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir\\dir1 echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib -H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-d*", TRUE, FALSE, "attr-d*" },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-d*", TRUE, FALSE, "attr-d*" },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib +H attr-dir\\d*", TRUE, FALSE, "attr-dir\\d*" },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-dir\\d*", TRUE, FALSE, "attr-dir\\d*" },
    { __LINE__, 0,      "attrib attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib -H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib -H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },

    /* /S attr-dir, attr-dir\\dir1 */
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-dir", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir\\dir1 echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-dir\\dir1", TRUE, FALSE, "attr-dir\\dir1", },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, "attr-dir\\dir1" },
    { __LINE__, 0,      "attrib /S -H attr-dir\\dir1", TRUE, FALSE, "attr-dir\\dir1" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-dir", TRUE, FALSE, "attr-dir" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S -H attr-dir", TRUE, FALSE, "attr-dir" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-d*", TRUE, FALSE, "attr-d*" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S -H attr-d*", TRUE, FALSE, "attr-d*" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-dir\\d*", TRUE, FALSE, "attr-dir\\d*" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S -H attr-dir\\d*", TRUE, FALSE, "attr-dir\\d*" },
    { __LINE__, 0,      "attrib /S attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S -H attr-dir\\dir1", TRUE, FALSE, "attr-dir\\dir1" },
    { __LINE__, 0,      "attrib /S -H attr-dir", TRUE, FALSE, "attr-dir" },
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },

    /* /S /D attr-dir, attr-dir\\dir1 */
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir\\dir1 echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-d*", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-d*", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D +H attr-dir\\d*", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-dir\\d*", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir\\dir1", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S /D -H attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D -H attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },

    /* /S attr-dir, attr-dir\\dir1\\file.txt */
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S /D attr-dir", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "cmd /c mkdir attr-dir\\dir1", FALSE, FALSE },
    { __LINE__, 0,      "cmd /c if exist attr-dir\\dir1 echo OK", TRUE, FALSE, "OK" },
    { __LINE__, 0,      "cmd /c copy NUL attr-dir\\dir1\\attr-test.txt ", TRUE, FALSE },
    { __LINE__, 0,      "attrib attr-dir\\dir1\\attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-dir\\dir1\\attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H attr-dir\\dir1\\attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H attr-test.txt", FALSE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S +H", TRISTATE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S attr-tes*.*", TRUE, FALSE, " H " },
    { __LINE__, 0,      "attrib /S -H", TRISTATE, FALSE },
    { __LINE__, 0,      "attrib /S attr-test.txt", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "attrib /S attr-tes*.*", TRUE, FALSE, NULL, NULL, " H " },
    { __LINE__, 0,      "cmd /c if exist attr-dir/dir1/test.txt attrib -H attr-dir/dir1/test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-dir/dir1/test.txt del /Q attr-dir/dir1/test.txt" },
    { __LINE__, 0,      "cmd /c if exist attr-dir rmdir /s /q attr-dir" },

};

static BOOL MyDuplicateHandle(HANDLE hFile, PHANDLE phFile, BOOL bInherit)
{
    HANDLE hProcess = GetCurrentProcess();
    return DuplicateHandle(hProcess, hFile, hProcess, phFile, 0,
                           bInherit, DUPLICATE_SAME_ACCESS);
}

static BOOL PrepareForRedirect(STARTUPINFOA *psi, PHANDLE phInputWrite,
                               PHANDLE phOutputRead, PHANDLE phErrorRead)
{
    HANDLE hInputRead = NULL, hInputWriteTmp = NULL;
    HANDLE hOutputReadTmp = NULL, hOutputWrite = NULL;
    HANDLE hErrorReadTmp = NULL, hErrorWrite = NULL;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };

    psi->hStdInput = NULL;
    psi->hStdOutput = NULL;
    psi->hStdError = NULL;

    if (phInputWrite)
    {
        if (CreatePipe(&hInputRead, &hInputWriteTmp, &sa, 0))
        {
            if (!MyDuplicateHandle(hInputWriteTmp, phInputWrite, FALSE))
                goto failed;

            CloseHandle(hInputWriteTmp);
        }
        else
            goto failed;
    }

    if (phOutputRead)
    {
        if (CreatePipe(&hOutputReadTmp, &hOutputWrite, &sa, 0))
        {
            if (!MyDuplicateHandle(hOutputReadTmp, phOutputRead, FALSE))
                goto failed;

            CloseHandle(hOutputReadTmp);
        }
        else
            goto failed;
    }

    if (phOutputRead && phOutputRead == phErrorRead)
    {
        if (!MyDuplicateHandle(hOutputWrite, &hErrorWrite, TRUE))
            goto failed;
    }
    else if (phErrorRead)
    {
        if (CreatePipe(&hErrorReadTmp, &hErrorWrite, &sa, 0))
        {
            if (!MyDuplicateHandle(hErrorReadTmp, phErrorRead, FALSE))
                goto failed;
            CloseHandle(hErrorReadTmp);
        }
        else
            goto failed;
    }

    if (phInputWrite)
        psi->hStdInput = hInputRead;
    if (phOutputRead)
        psi->hStdOutput = hOutputWrite;
    if (phErrorRead)
        psi->hStdError = hErrorWrite;

    return TRUE;

failed:
    CloseHandle(hInputRead);
    CloseHandle(hInputWriteTmp);
    CloseHandle(hOutputReadTmp);
    CloseHandle(hOutputWrite);
    CloseHandle(hErrorReadTmp);
    CloseHandle(hErrorWrite);
    return FALSE;
}

static void DoTestEntry(const TEST_ENTRY *pEntry)
{
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD dwExitCode, dwWait;
    HANDLE hOutputRead = NULL;
    HANDLE hErrorRead = NULL;
    DWORD dwRead;
    BOOL bStdOutput, bStdError;
    CHAR szOut[512], szErr[512];

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;

    if (!PrepareForRedirect(&si, NULL, &hOutputRead, &hErrorRead))
    {
        skip("PrepareForRedirect failed\n");
        return;
    }

    if (CreateProcessA(NULL, (char *)pEntry->cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        CloseHandle(si.hStdInput);
        dwWait = WaitForSingleObject(pi.hProcess, TIMEOUT);
        if (dwWait == WAIT_TIMEOUT)
        {
            TerminateProcess(pi.hProcess, 9999);
        }
        GetExitCodeProcess(pi.hProcess, &dwExitCode);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    else
    {
        dwExitCode = 8888;
    }

    ZeroMemory(szOut, sizeof(szOut));
    PeekNamedPipe(hOutputRead, szOut, ARRAYSIZE(szOut), &dwRead, NULL, NULL);
    szOut[ARRAYSIZE(szOut) - 1] = 0;
    bStdOutput = dwRead != 0;

    ZeroMemory(szErr, sizeof(szErr));
    PeekNamedPipe(hErrorRead, szErr, ARRAYSIZE(szErr), &dwRead, NULL, NULL);
    szErr[ARRAYSIZE(szErr) - 1] = 0;
    bStdError = dwRead != 0;

    if (si.hStdInput)
        CloseHandle(si.hStdInput);
    if (si.hStdOutput)
        CloseHandle(si.hStdOutput);
    if (si.hStdError)
        CloseHandle(si.hStdError);

    ok(pEntry->bStdOutput == bStdOutput || pEntry->bStdOutput == TRISTATE,
       "Line %u: bStdOutput %d vs %d\n",
       pEntry->line, pEntry->bStdOutput, bStdOutput);

    ok(pEntry->bStdError == bStdError || pEntry->bStdOutput == TRISTATE,
       "Line %u: bStdError %d vs %d\n",
       pEntry->line, pEntry->bStdError, bStdError);

    ok(pEntry->dwExitCode == dwExitCode,
       "Line %u: dwExitCode %ld vs %ld\n",
       pEntry->line, pEntry->dwExitCode, dwExitCode);

    if (pEntry->OutputContains)
    {
        ok(strstr(szOut, pEntry->OutputContains) != NULL,
           "Line %u: szOut was '%s'\n",
           pEntry->line, szOut);
    }

    if (pEntry->ErrorContains)
    {
        ok(strstr(szErr, pEntry->ErrorContains) != NULL,
           "Line %u: szErr was '%s'\n",
           pEntry->line, szErr);
    }

    if (pEntry->OutputNotContains)
    {
        ok(strstr(szOut, pEntry->OutputNotContains) == NULL,
           "Line %u: szOut was '%s'\n",
           pEntry->line, szOut);
    }

    if (pEntry->ErrorNotContains)
    {
        ok(strstr(szErr, pEntry->ErrorNotContains) == NULL,
           "Line %u: szErr was '%s'\n",
           pEntry->line, szErr);
    }
}

START_TEST(exit)
{
    SIZE_T i;
    for (i = 0; i < ARRAYSIZE(s_exit_entries); ++i)
    {
        DoTestEntry(&s_exit_entries[i]);
    }
}

START_TEST(echo)
{
    SIZE_T i;
    for (i = 0; i < ARRAYSIZE(s_echo_entries); ++i)
    {
        DoTestEntry(&s_echo_entries[i]);
    }
}

START_TEST(quote)
{
    TEST_ENTRY Entry = { __LINE__, 1234 };
    CHAR TempPath[MAX_PATH];
    CHAR BatchPath[MAX_PATH];
    CHAR CommandLine[MAX_PATH * 2];
    HANDLE File;
    DWORD Written;
    static const CHAR BatchBody[] = "@echo off\r\necho CMD_QUOTE_BATCH_RAN\r\nexit 1234\r\n";

    if (!GetTempPathA(ARRAYSIZE(TempPath), TempPath))
    {
        skip("GetTempPathA failed: %lu\n", GetLastError());
        return;
    }

    if (!GetTempFileNameA(TempPath, "cmd", 0, BatchPath))
    {
        skip("GetTempFileNameA failed: %lu\n", GetLastError());
        return;
    }

    DeleteFileA(BatchPath);
    lstrcpyA(BatchPath + lstrlenA(BatchPath) - 4, ".cmd");
    File = CreateFileA(BatchPath,
                       GENERIC_WRITE,
                       0,
                       NULL,
                       CREATE_ALWAYS,
                       FILE_ATTRIBUTE_NORMAL,
                       NULL);
    if (File == INVALID_HANDLE_VALUE)
    {
        skip("CreateFileA(%s) failed: %lu\n", BatchPath, GetLastError());
        return;
    }

    ok(WriteFile(File, BatchBody, sizeof(BatchBody) - 1, &Written, NULL),
       "WriteFile failed: %lu\n", GetLastError());
    CloseHandle(File);

    sprintf(CommandLine, "cmd /c \"\"%s\" \"", BatchPath);
    Entry.cmdline = CommandLine;
    Entry.bStdOutput = TRUE;
    Entry.OutputContains = "CMD_QUOTE_BATCH_RAN";
    DoTestEntry(&Entry);

    DeleteFileA(BatchPath);
}

START_TEST(cd)
{
    SIZE_T i;
    for (i = 0; i < ARRAYSIZE(s_cd_entries); ++i)
    {
        DoTestEntry(&s_cd_entries[i]);
    }
}

START_TEST(pushd)
{
    SIZE_T i;
    for (i = 0; i < ARRAYSIZE(s_pushd_entries); ++i)
    {
        DoTestEntry(&s_pushd_entries[i]);
    }
}

START_TEST(attrib)
{
    SIZE_T i;
    for (i = 0; i < ARRAYSIZE(s_attrib_entries); ++i)
    {
        DoTestEntry(&s_attrib_entries[i]);
    }
}

static BOOL CreateTestFile(PCSTR Path, DWORD Attributes)
{
    HANDLE File = CreateFileA(Path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, Attributes, NULL);
    if (File == INVALID_HANDLE_VALUE)
        return FALSE;
    CloseHandle(File);
    return TRUE;
}

static void DoRenTest(INT line, DWORD dwExitCode, BOOL bStdError, PCSTR Format, PCSTR Dir)
{
    TEST_ENTRY Entry = { line, dwExitCode };
    CHAR CommandLine[MAX_PATH * 4];

    sprintf(CommandLine, Format, Dir, Dir);
    Entry.cmdline = CommandLine;
    Entry.bStdError = bStdError;
    DoTestEntry(&Entry);
}

START_TEST(ren)
{
    CHAR TempPath[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH];

    if (!GetTempPathA(ARRAYSIZE(TempPath), TempPath))
    {
        skip("GetTempPathA failed: %lu\n", GetLastError());
        return;
    }
    sprintf(Dir, "%scmd_ren_test", TempPath);
    CreateDirectoryA(Dir, NULL);

    sprintf(Path, "%s\\plain.txt", Dir);
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Path, GetLastError());
    sprintf(Path, "%s\\other.txt", Dir);
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Path, GetLastError());
    sprintf(Path, "%s\\hidden.txt", Dir);
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_HIDDEN), "CreateFile(%s) failed: %lu\n", Path, GetLastError());

    /* A full source path with a bare destination name renames in that directory */
    DoRenTest(__LINE__, 0, FALSE, "cmd /c ren \"%s\\plain.txt\" renamed.txt", Dir);
    sprintf(Path, "%s\\renamed.txt", Dir);
    ok(GetFileAttributesA(Path) != INVALID_FILE_ATTRIBUTES, "%s was not created\n", Path);
    sprintf(Path, "%s\\plain.txt", Dir);
    ok(GetFileAttributesA(Path) == INVALID_FILE_ATTRIBUTES, "%s still exists\n", Path);

    /* Failures report an error and set the errorlevel */
    DoRenTest(__LINE__, 1, TRUE, "cmd /c ren \"%s\\nosuch.txt\" x.txt", Dir);
    DoRenTest(__LINE__, 1, TRUE, "cmd /c ren \"%s\\renamed.txt\" other.txt", Dir);
    /* An existing target is reported in cmd's own words */
    {
        TEST_ENTRY Entry = { __LINE__, 1 };
        CHAR CommandLine[MAX_PATH * 2];

        sprintf(CommandLine, "cmd /c ren \"%s\\renamed.txt\" other.txt", Dir);
        Entry.cmdline = CommandLine;
        Entry.bStdError = TRUE;
        Entry.ErrorContains = "A duplicate file name exists, or the file cannot be found.";
        DoTestEntry(&Entry);
    }
    /* Hidden (and system) files are not matched, like a missing file */
    DoRenTest(__LINE__, 1, TRUE, "cmd /c ren \"%s\\hidden.txt\" shown.txt", Dir);
    sprintf(Path, "%s\\hidden.txt", Dir);
    ok(GetFileAttributesA(Path) != INVALID_FILE_ATTRIBUTES, "%s was renamed\n", Path);

    /* The help lists no switch that does nothing (/Q, /T): REN is silent
     * like Windows' */
    {
        static const TEST_ENTRY HelpEntries[] =
        {
            { __LINE__, 0, "cmd /c ren /?", TRUE, FALSE, "REN", NULL, "/Q", NULL },
            { __LINE__, 0, "cmd /c ren /?", TRUE, FALSE, "REN", NULL, "/T", NULL },
        };
        DoTestEntry(&HelpEntries[0]);
        DoTestEntry(&HelpEntries[1]);
    }

    sprintf(Path, "%s\\renamed.txt", Dir);
    DeleteFileA(Path);
    sprintf(Path, "%s\\other.txt", Dir);
    DeleteFileA(Path);
    sprintf(Path, "%s\\hidden.txt", Dir);
    SetFileAttributesA(Path, FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(Path);
    RemoveDirectoryA(Dir);
}

START_TEST(copy)
{
    CHAR TempPath[MAX_PATH], Dir[MAX_PATH], Src[MAX_PATH], Dst[MAX_PATH];
    CHAR CommandLine[MAX_PATH * 4];
    HANDLE hDst;
    TEST_ENTRY Entry = { 0 };

    if (!GetTempPathA(ARRAYSIZE(TempPath), TempPath))
    {
        skip("GetTempPathA failed: %lu\n", GetLastError());
        return;
    }
    sprintf(Dir, "%scmd_copy_test", TempPath);
    CreateDirectoryA(Dir, NULL);
    sprintf(Src, "%s\\src.txt", Dir);
    sprintf(Dst, "%s\\dst.txt", Dir);
    ok(CreateTestFile(Src, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Src, GetLastError());

    /* A copy that succeeds is a success for && and || */
    Entry.bStdOutput = TRISTATE;
    Entry.cmdline = CommandLine;
    Entry.line = __LINE__;
    Entry.dwExitCode = 1234;
    sprintf(CommandLine, "cmd /c copy /y \"%s\" \"%s\" && exit 1234", Src, Dst);
    DoTestEntry(&Entry);
    Entry.line = __LINE__;
    Entry.dwExitCode = 0;
    sprintf(CommandLine, "cmd /c copy /y \"%s\" \"%s\" || exit 1234", Src, Dst);
    DoTestEntry(&Entry);

    /* A copy whose destination cannot be written (here: held open without
     * sharing; a full volume takes the same path) is a failure for && and ||,
     * not only for %ERRORLEVEL% */
    hDst = CreateFileA(Dst, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok(hDst != INVALID_HANDLE_VALUE, "CreateFile(%s) failed: %lu\n", Dst, GetLastError());
    if (hDst != INVALID_HANDLE_VALUE)
    {
        Entry.line = __LINE__;
        Entry.dwExitCode = 1;
        sprintf(CommandLine, "cmd /c copy /y \"%s\" \"%s\" && exit 1234", Src, Dst);
        DoTestEntry(&Entry);
        Entry.line = __LINE__;
        Entry.dwExitCode = 1234;
        sprintf(CommandLine, "cmd /c copy /y \"%s\" \"%s\" || exit 1234", Src, Dst);
        DoTestEntry(&Entry);
        Entry.line = __LINE__;
        Entry.dwExitCode = 1;
        sprintf(CommandLine, "cmd /c copy /y \"%s\" \"%s\"", Src, Dst);
        DoTestEntry(&Entry);
        CloseHandle(hDst);
    }

    /* Errors go to the standard error: a missing source is reported there,
     * so that "copy ... >nul" still shows why nothing was copied */
    {
        TEST_ENTRY Missing = { __LINE__, 1 };

        sprintf(CommandLine, "cmd /c copy /y \"%s\\nosuch.txt\" \"%s\"", Dir, Dst);
        Missing.cmdline = CommandLine;
        Missing.bStdOutput = TRISTATE;
        Missing.bStdError = TRUE;
        Missing.ErrorContains = "cannot find";
        Missing.OutputNotContains = "cannot find";
        DoTestEntry(&Missing);
    }

    DeleteFileA(Dst);
    DeleteFileA(Src);
    RemoveDirectoryA(Dir);
}

START_TEST(vol)
{
    static const TEST_ENTRY Entries[] =
    {
        /* A volume that can be read is a success, for %ERRORLEVEL% and for && */
        { __LINE__, 0,    "cmd /c vol", TRUE, FALSE, "Volume" },
        { __LINE__, 0,    "cmd /c vol C:", TRUE, FALSE, "Volume" },
        { __LINE__, 1234, "cmd /c vol C: && exit 1234", TRUE, FALSE },
        { __LINE__, 0,    "cmd /c vol C: || exit 1234", TRUE, FALSE },
        /* An invalid drive is a failure */
        { __LINE__, 1,    "cmd /c vol 1:", FALSE, TRUE },
    };
    UINT i;

    for (i = 0; i < ARRAYSIZE(Entries); ++i)
        DoTestEntry(&Entries[i]);
}

START_TEST(pathext)
{
    static const char Batch[] = "@echo launcher-ok\r\n";
    CHAR Temp[MAX_PATH], Dir[MAX_PATH], Script[MAX_PATH + 12], Cmd[MAX_PATH + 16];
    CHAR CommandLine[MAX_PATH + 64];
    TEST_ENTRY Entry = {__LINE__, 0, CommandLine, TRUE, FALSE, "launcher-ok\r\n"};
    DWORD Written, Length;
    HANDLE File;

    Length = GetTempPathA(ARRAYSIZE(Temp), Temp);
    if (!Length || Length >= ARRAYSIZE(Temp) ||
        !GetTempFileNameA(Temp, "ext", 0, Dir) ||
        !DeleteFileA(Dir) || !CreateDirectoryA(Dir, NULL))
    {
        skip("Cannot create test directory, error %lu\n", GetLastError());
        return;
    }

    sprintf(Script, "%s\\launcher", Dir);
    sprintf(Cmd, "%s.cmd", Script);
    File = CreateFileA(Cmd, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (File != INVALID_HANDLE_VALUE)
    {
        ok(WriteFile(File, Batch, sizeof(Batch) - 1, &Written, NULL) &&
           Written == sizeof(Batch) - 1, "Failed to write launcher\n");
        CloseHandle(File);
        ok(CreateTestFile(Script, FILE_ATTRIBUTE_NORMAL), "Failed to create extensionless file\n");
        sprintf(CommandLine, "cmd /d /c \"%s\"", Script);
        DoTestEntry(&Entry);
        sprintf(CommandLine, "cmd /d /c \"%s\"", Cmd);
        Entry.line = __LINE__;
        DoTestEntry(&Entry);
        DeleteFileA(Script);
        DeleteFileA(Cmd);
    }
    else
    {
        skip("Cannot create launcher, error %lu\n", GetLastError());
    }

    RemoveDirectoryA(Dir);
}

START_TEST(del)
{
    CHAR TempPath[MAX_PATH], Dir[MAX_PATH], Path[MAX_PATH];
    CHAR CommandLine[MAX_PATH * 2];
    TEST_ENTRY Entry = { 0 };

    if (!GetTempPathA(ARRAYSIZE(TempPath), TempPath))
    {
        skip("GetTempPathA failed: %lu\n", GetLastError());
        return;
    }
    sprintf(Dir, "%scmd_del_test", TempPath);
    CreateDirectoryA(Dir, NULL);
    sprintf(Path, "%s\\file.txt", Dir);
    Entry.cmdline = CommandLine;

    /* A plain DEL of a file prints nothing at all */
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Path, GetLastError());
    Entry.line = __LINE__;
    sprintf(CommandLine, "cmd /c del \"%s\"", Path);
    DoTestEntry(&Entry);
    ok(GetFileAttributesA(Path) == INVALID_FILE_ATTRIBUTES, "%s still exists\n", Path);

    /* DEL /S reports each deleted file on standard output */
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Path, GetLastError());
    Entry.line = __LINE__;
    Entry.bStdOutput = TRUE;
    Entry.OutputContains = "file.txt";
    sprintf(CommandLine, "cmd /c del /s \"%s\"", Path);
    DoTestEntry(&Entry);
    ok(GetFileAttributesA(Path) == INVALID_FILE_ATTRIBUTES, "%s still exists\n", Path);

    /* ... unless /Q asks it to be quiet */
    ok(CreateTestFile(Path, FILE_ATTRIBUTE_NORMAL), "CreateFile(%s) failed: %lu\n", Path, GetLastError());
    Entry.line = __LINE__;
    Entry.bStdOutput = FALSE;
    Entry.OutputContains = NULL;
    sprintf(CommandLine, "cmd /c del /s /q \"%s\"", Path);
    DoTestEntry(&Entry);
    ok(GetFileAttributesA(Path) == INVALID_FILE_ATTRIBUTES, "%s still exists\n", Path);

    RemoveDirectoryA(Dir);
}
