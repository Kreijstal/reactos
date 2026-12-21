/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS System Libraries
 * FILE:            dll/win32/kernel32/include/console.h
 * PURPOSE:         Console API Client Definitions
 * PROGRAMMERS:     Hermes Belusca-Maito (hermes.belusca@sfr.fr)
 */

#pragma once

/* CONSTANTS ******************************************************************/

#define HANDLE_DETACHED_PROCESS     (HANDLE)-1
#define HANDLE_CREATE_NEW_CONSOLE   (HANDLE)-2
#define HANDLE_CREATE_NO_WINDOW     (HANDLE)-3
#if DLL_EXPORT_VERSION >= 0x0A00
#define HANDLE_PSEUDOCONSOLE        (HANDLE)-4
HANDLE BasepGetPtyReference(PVOID Pty);
DWORD BasepGetPtyHost(HANDLE Reference);
BOOL BasepInitPtyHandles(VOID);
HANDLE BasepResolvePtyHandle(HANDLE Handle);

/* Keep the CSRSS console signature in bits 0..1. Bits 2..3 select
 * one of the three initial slots and bits 4..27 hold the NT handle
 * index (aligned handles have two zero low bits). */
#define BASE_PTY_TAG          0x40000000u
#define BASE_PTY_EVENT_MASK   0x0ffffff0u
#define BASE_PTY_SLOT_MASK    0x0000000fu
#define BasepIsPtyHandle(h) \
    (((ULONG_PTR)(h) & ~(ULONG_PTR)(BASE_PTY_EVENT_MASK | 0xcu)) == (BASE_PTY_TAG | 3))
#define BasepPtyEvent(h) ULongToHandle((HandleToULong(h) & BASE_PTY_EVENT_MASK) >> 2)
#define BasepPtyHandle(event, slot) \
    ULongToHandle(BASE_PTY_TAG | (HandleToULong(event) << 2) | (HandleToULong(slot) & BASE_PTY_SLOT_MASK))
#else
#define BasepResolvePtyHandle(h) (h)
#endif

#define TO_LPC_CONSOLE_HANDLE(h) TO_LPC_HANDLE(BasepResolvePtyHandle(h))


/* FUNCTION PROTOTYPES ********************************************************/

BOOLEAN
WINAPI
ConDllInitialize(IN ULONG Reason,
                 IN PWSTR SessionDir);

VOID
InitializeCtrlHandling(VOID);

DWORD
WINAPI
ConsoleControlDispatcher(IN LPVOID lpThreadParameter);

DWORD
WINAPI
PropDialogHandler(IN LPVOID lpThreadParameter);

BOOL WINAPI
GetConsoleHandleInformation(IN HANDLE hHandle,
                            OUT LPDWORD lpdwFlags);

BOOL WINAPI
SetConsoleHandleInformation(IN HANDLE hHandle,
                            IN DWORD dwMask,
                            IN DWORD dwFlags);

HANDLE
TranslateStdHandle(HANDLE hHandle);

VOID
SetTEBLangID(VOID);

VOID
SetUpConsoleInfo(IN BOOLEAN CaptureTitle,
                 IN OUT LPDWORD pTitleLength,
                 IN OUT LPWSTR* lpTitle OPTIONAL,
                 IN OUT LPDWORD pDesktopLength,
                 IN OUT LPC_PTRTYPE(LPWSTR)* lpDesktop OPTIONAL,
                 IN OUT PCONSOLE_START_INFO ConsoleStartInfo);

VOID
SetUpHandles(IN PCONSOLE_START_INFO ConsoleStartInfo);

VOID
InitExeName(VOID);

VOID
SetUpAppName(IN BOOLEAN CaptureStrings,
             IN OUT LPDWORD CurDirLength,
             IN OUT LPWSTR* CurDir,
             IN OUT LPDWORD AppNameLength,
             IN OUT LPWSTR* AppName);

USHORT
GetCurrentExeName(OUT PWCHAR ExeName,
                  IN USHORT BufferSize);

LPCWSTR
IntCheckForConsoleFileName(IN LPCWSTR pszName,
                           IN DWORD dwDesiredAccess);

/* EOF */
