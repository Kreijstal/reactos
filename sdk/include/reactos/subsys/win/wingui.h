/*
 * PROJECT:     ReactOS Win32 subsystem
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Whether the Windows subsystem has its GUI part
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#pragma once

/*
 * The Session Manager loads the kernel-mode part of the Windows subsystem
 * (win32k.sys) only when the "Kmode" value of its SubSystems key names it,
 * and CSRSS loads only the server DLLs that its command line names.  An image
 * like Nano Server has neither: there is no window station, no desktop and
 * no USER server, and user32.dll and gdi32.dll cannot be initialized, so the
 * system processes must not load them.
 *
 * win32k creates the WindowStations directory of a session when the USER
 * server of its CSRSS initializes it.  The Session Manager starts Winlogon
 * only once that CSRSS is initialized, so for Winlogon and everything that
 * Winlogon starts, the directory tells whether the GUI is there.
 *
 * Needs <ndk/obfuncs.h> and <ndk/rtlfuncs.h>.
 */
static __inline
BOOLEAN
IsWindowsGuiSubsystemPresent(VOID)
{
    WCHAR Buffer[64], Number[12];
    UNICODE_STRING DirName, SessionId;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE DirHandle;
    NTSTATUS Status;

    /* \Sessions\<SessionId>\Windows\WindowStations */
    RtlInitEmptyUnicodeString(&DirName, Buffer, sizeof(Buffer));
    RtlInitEmptyUnicodeString(&SessionId, Number, sizeof(Number));
    Status = RtlIntegerToUnicodeString(NtCurrentPeb()->SessionId, 10, &SessionId);
    if (NT_SUCCESS(Status))
        Status = RtlAppendUnicodeToString(&DirName, L"\\Sessions\\");
    if (NT_SUCCESS(Status))
        Status = RtlAppendUnicodeStringToString(&DirName, &SessionId);
    if (NT_SUCCESS(Status))
        Status = RtlAppendUnicodeToString(&DirName, L"\\Windows\\WindowStations");
    if (!NT_SUCCESS(Status))
        return FALSE;

    InitializeObjectAttributes(&ObjectAttributes, &DirName,
                               OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenDirectoryObject(&DirHandle, DIRECTORY_QUERY, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
        return FALSE;

    NtClose(DirHandle);
    return TRUE;
}
