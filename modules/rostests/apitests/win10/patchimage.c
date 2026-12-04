/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Patching code of a suspended child the way sandboxes do
 */
#include <apitest.h>

/*
 * The Chromium sandbox patches the system call stubs of ntdll in a child it
 * created suspended: VirtualProtectEx to PAGE_WRITECOPY, WriteProcessMemory,
 * and VirtualProtectEx back to the old protection. The page must then be
 * executable again, with the new bytes, in the child only.
 */
static void test_patch_child(void)
{
    WCHAR CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    MEMORY_BASIC_INFORMATION Info;
    BYTE *Stub, Original[16], Patched[16], Read[16];
    DWORD OldProtect, Dummy, ExitCode;
    SIZE_T Done;

    /* A stub the child does not need to exit: NtYieldExecution */
    Stub = (BYTE *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtYieldExecution");
    ok(Stub != NULL, "No NtYieldExecution\n");
    if (!Stub) return;
    memcpy(Original, Stub, sizeof(Original));

    GetSystemDirectoryW(CommandLine, MAX_PATH);
    wcscat(CommandLine, L"\\cmd.exe /c exit 7");
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                        NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        skip("CreateProcess failed: %lu\n", GetLastError());
        return;
    }

    ok(VirtualQueryEx(ProcessInfo.hProcess, Stub, &Info, sizeof(Info)) == sizeof(Info), "VirtualQueryEx failed\n");
    ok(Info.Protect == PAGE_EXECUTE_READ, "Stub page protection 0x%lx\n", Info.Protect);

    ok(VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Patched), PAGE_WRITECOPY, &OldProtect),
       "VirtualProtectEx failed: %lu\n", GetLastError());
    ok(OldProtect == PAGE_EXECUTE_READ, "Old protection 0x%lx\n", OldProtect);

    /* Same length, one byte changed; the child does not run until it is undone */
    memcpy(Patched, Original, sizeof(Patched));
    Patched[sizeof(Patched) - 1] ^= 0xFF;
    ok(WriteProcessMemory(ProcessInfo.hProcess, Stub, Patched, sizeof(Patched), &Done) && Done == sizeof(Patched),
       "WriteProcessMemory failed: %lu\n", GetLastError());

    ok(VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Patched), OldProtect, &Dummy),
       "Restoring the protection failed: %lu\n", GetLastError());
    ok(Dummy == PAGE_WRITECOPY || Dummy == PAGE_READWRITE, "Protection while patched 0x%lx\n", Dummy);

    ok(VirtualQueryEx(ProcessInfo.hProcess, Stub, &Info, sizeof(Info)) == sizeof(Info), "VirtualQueryEx failed\n");
    ok(Info.Protect == PAGE_EXECUTE_READ, "Restored protection 0x%lx\n", Info.Protect);

    ok(ReadProcessMemory(ProcessInfo.hProcess, Stub, Read, sizeof(Read), &Done), "ReadProcessMemory failed\n");
    ok(!memcmp(Read, Patched, sizeof(Read)), "The child does not see the patch\n");
    ok(!memcmp(Stub, Original, sizeof(Original)), "The patch leaked into this process\n");

    /* Undo the patch so the child runs normally, then let it run: it
       executes code on the page that was patched */
    VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Original), PAGE_WRITECOPY, &OldProtect);
    WriteProcessMemory(ProcessInfo.hProcess, Stub, Original, sizeof(Original), &Done);
    VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Original), OldProtect, &Dummy);

    ResumeThread(ProcessInfo.hThread);
    ok(WaitForSingleObject(ProcessInfo.hProcess, 30000) == WAIT_OBJECT_0, "The child did not exit\n");
    ok(GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode), "GetExitCodeProcess failed\n");
    ok(ExitCode == 7, "The child exited with 0x%lx\n", ExitCode);

    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}

/*
 * Hooking libraries use other protections for the same job, such as
 * PAGE_EXECUTE_READWRITE, and patch several stubs of one page. The child
 * then runs code on the patched page.
 */
static void test_patch_protections(void)
{
    static const DWORD Protections[] = { PAGE_WRITECOPY, PAGE_EXECUTE_READWRITE,
                                         PAGE_EXECUTE_WRITECOPY, PAGE_READWRITE };
    WCHAR CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    MEMORY_BASIC_INFORMATION Info;
    BYTE *Stubs[2], Bytes[32];
    DWORD OldProtect, Dummy, ExitCode;
    SIZE_T Done;
    unsigned i, j;

    /* Two stubs of one page that cmd.exe runs */
    Stubs[0] = (BYTE *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtClose");
    Stubs[1] = (BYTE *)((ULONG_PTR)Stubs[0] + 32);
    if (((ULONG_PTR)Stubs[0] & ~0xFFF) != ((ULONG_PTR)Stubs[1] & ~0xFFF))
        Stubs[1] = Stubs[0] - 32;

    for (i = 0; i < ARRAYSIZE(Protections); i++)
    {
        GetSystemDirectoryW(CommandLine, MAX_PATH);
        wcscat(CommandLine, L"\\cmd.exe /c exit 7");
        if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                            NULL, NULL, &StartupInfo, &ProcessInfo))
        {
            skip("CreateProcess failed: %lu\n", GetLastError());
            return;
        }

        /* Rewrite the stubs with their own bytes, twice */
        for (j = 0; j < 4; j++)
        {
            BYTE *Stub = Stubs[j % 2];

            memcpy(Bytes, Stub, sizeof(Bytes));
            ok(VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Bytes), Protections[i], &OldProtect),
               "0x%lx: VirtualProtectEx failed: %lu\n", Protections[i], GetLastError());
            ok(OldProtect == PAGE_EXECUTE_READ || OldProtect == PAGE_EXECUTE_WRITECOPY,
               "0x%lx/%u: old protection 0x%lx\n", Protections[i], j, OldProtect);
            ok(WriteProcessMemory(ProcessInfo.hProcess, Stub, Bytes, sizeof(Bytes), &Done),
               "0x%lx: WriteProcessMemory failed: %lu\n", Protections[i], GetLastError());
            ok(VirtualProtectEx(ProcessInfo.hProcess, Stub, sizeof(Bytes), OldProtect, &Dummy),
               "0x%lx: restoring failed: %lu\n", Protections[i], GetLastError());
        }

        ok(VirtualQueryEx(ProcessInfo.hProcess, Stubs[0], &Info, sizeof(Info)) == sizeof(Info), "VirtualQueryEx failed\n");
        ok(Info.Protect == PAGE_EXECUTE_READ || Info.Protect == PAGE_EXECUTE_WRITECOPY,
           "0x%lx: restored protection 0x%lx\n", Protections[i], Info.Protect);

        ResumeThread(ProcessInfo.hThread);
        ok(WaitForSingleObject(ProcessInfo.hProcess, 30000) == WAIT_OBJECT_0, "0x%lx: the child did not exit\n", Protections[i]);
        GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
        ok(ExitCode == 7, "0x%lx: the child exited with 0x%lx\n", Protections[i], ExitCode);
        if (ExitCode != 7) TerminateProcess(ProcessInfo.hProcess, 0);

        CloseHandle(ProcessInfo.hThread);
        CloseHandle(ProcessInfo.hProcess);
    }
}

/*
 * Every page of the code section of a fresh child's ntdll is
 * PAGE_EXECUTE_READ, whether the child touched it yet or not, and
 * VirtualProtectEx reports that as the old protection.
 */
static void test_child_code_protection(void)
{
    WCHAR CommandLine[MAX_PATH + 32];
    STARTUPINFOW StartupInfo = { sizeof(StartupInfo) };
    PROCESS_INFORMATION ProcessInfo;
    MEMORY_BASIC_INFORMATION Info;
    PIMAGE_NT_HEADERS Nt;
    PIMAGE_SECTION_HEADER Section;
    BYTE *Base = (BYTE *)GetModuleHandleW(L"ntdll.dll"), *Page, *End;
    DWORD OldProtect, Dummy, Bad = 0, BadQuery = 0;
    unsigned i;

    GetSystemDirectoryW(CommandLine, MAX_PATH);
    wcscat(CommandLine, L"\\cmd.exe /c exit 7");
    if (!CreateProcessW(NULL, CommandLine, NULL, NULL, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                        NULL, NULL, &StartupInfo, &ProcessInfo))
    {
        skip("CreateProcess failed: %lu\n", GetLastError());
        return;
    }

    Nt = (PIMAGE_NT_HEADERS)(Base + ((PIMAGE_DOS_HEADER)Base)->e_lfanew);
    Section = IMAGE_FIRST_SECTION(Nt);
    for (i = 0; i < Nt->FileHeader.NumberOfSections; i++, Section++)
    {
        if (!(Section->Characteristics & IMAGE_SCN_MEM_EXECUTE))
            continue;

        End = Base + Section->VirtualAddress + Section->Misc.VirtualSize;
        for (Page = Base + Section->VirtualAddress; Page < End; Page += 0x1000)
        {
            if (VirtualQueryEx(ProcessInfo.hProcess, Page, &Info, sizeof(Info)) != sizeof(Info) ||
                Info.Protect != PAGE_EXECUTE_READ)
            {
                if (!BadQuery++)
                    ok(0, "Page %p of the child is 0x%lx\n", Page, Info.Protect);
            }

            if (!VirtualProtectEx(ProcessInfo.hProcess, Page + 0x10, 0x10, PAGE_WRITECOPY, &OldProtect) ||
                OldProtect != PAGE_EXECUTE_READ)
            {
                if (!Bad++)
                    ok(0, "Page %p: old protection 0x%lx\n", Page, OldProtect);
            }
            /* Rewrite 16 bytes with their own value, as a patch would */
            WriteProcessMemory(ProcessInfo.hProcess, Page + 0x10, Page + 0x10, 0x10, NULL);
            VirtualProtectEx(ProcessInfo.hProcess, Page + 0x10, 0x10, OldProtect, &Dummy);
        }
    }
    ok(BadQuery == 0, "%lu pages reported a wrong protection\n", BadQuery);
    ok(Bad == 0, "%lu pages returned a wrong old protection\n", Bad);

    TerminateProcess(ProcessInfo.hProcess, 0);
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
}

START_TEST(patchimage)
{
    test_child_code_protection();
    test_patch_child();
    test_patch_protections();
}
