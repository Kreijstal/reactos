/* SPDX-License-Identifier: GPL-2.0-or-later
 * Native subsystem entry point for disposable ARM64 kernel test images.
 */
__declspec(dllimport) unsigned long __cdecl DbgPrint(const char *, ...);
__declspec(dllimport) long __stdcall NtTerminateProcess(void *, long);

void __stdcall
NativeEntry(void *peb)
{
#if defined(__i386__)
    const char *cpu = "i386";
#elif defined(__x86_64__)
    const char *cpu = "amd64";
#else
    const char *cpu = "arm64";
#endif
    DbgPrint("FEX native test reached %s entry point, PEB %p\n", cpu, peb);
    NtTerminateProcess((void *)-1, 0);
}
