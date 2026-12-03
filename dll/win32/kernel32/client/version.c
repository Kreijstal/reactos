/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS system libraries
 * FILE:            dll/win32/kernel32/client/version.c
 * PURPOSE:         Version functions
 * PROGRAMMER:      Ariadne (ariadne@xs4all.nl)
                    Ged Murphy (gedmurphy@reactos.org)
 */

#include <k32.h>
#include <initguid.h>
#include <compatguid_undoc.h>

#define NDEBUG
#include <debug.h>

/* GLOBALS ********************************************************************/

typedef struct _BASEP_VERSION
{
    ULONG Major;
    ULONG Minor;
    ULONG Build;
} BASEP_VERSION;

/* Reported to an application that does not declare it supports a newer version */
static const BASEP_VERSION BasepWin8Version = { 6, 2, 9200 };
/* Reported to an application whose PE header asks for at least 6.3 but below 10 */
static const BASEP_VERSION BasepWin81Version = { 6, 3, 9600 };

/* The versions an application has to declare in its manifest to see them, oldest first */
static const struct
{
    BASEP_VERSION Version;
    const GUID *Guid;
} BasepCompatVersions[] =
{
    { { 6, 3, 9600 }, &COMPAT_GUID_WIN81 },
    { { 10, 0, 0 }, &COMPAT_GUID_WIN10 },
};

static BASEP_VERSION BasepAppVersion;
static LONG BasepAppVersionState; /* 0: not computed, 1: no lie, 2: BasepAppVersion */

/* FUNCTIONS ******************************************************************/

static BOOLEAN
BasepIsVersionAtLeast(IN PRTL_OSVERSIONINFOW Real, IN const BASEP_VERSION *Version)
{
    return (Real->dwMajorVersion > Version->Major) ||
           (Real->dwMajorVersion == Version->Major && Real->dwMinorVersion >= Version->Minor);
}

/*
 * Windows 8.1 and later report Windows 8 (6.2.9200) to an application unless
 * its manifest declares a newer version with a supportedOS element. From
 * Windows 10 on, an application without any supportedOS element is also
 * believed when its PE header asks for 6.3 (Windows 8.1 is reported) or 10.0
 * (the real version is reported). RtlGetVersion keeps reporting the real one.
 */
static const BASEP_VERSION *
BasepGetAppVersion(IN PRTL_OSVERSIONINFOW Real)
{
    struct
    {
        DWORD ElementCount;
        COMPATIBILITY_CONTEXT_ELEMENT Elements[ANYSIZE_ARRAY];
    } *Compat = NULL;
    const BASEP_VERSION *Version;
    BOOLEAN HasOsElements = FALSE;
    PIMAGE_NT_HEADERS NtHeaders;
    SIZE_T Size = 0;
    LONG Newest, i;
    ULONG n;

    if (BasepAppVersionState)
        return (BasepAppVersionState == 2) ? &BasepAppVersion : NULL;

    /* Find the newest version the application has to opt in to */
    for (Newest = RTL_NUMBER_OF(BasepCompatVersions) - 1; Newest >= 0; Newest--)
    {
        if (BasepIsVersionAtLeast(Real, &BasepCompatVersions[Newest].Version))
            break;
    }

    if (Newest < 0)
    {
        /* Windows 8 and older report the real version */
        Version = NULL;
        goto Done;
    }

    Version = &BasepWin8Version;

    /* Look at the supportedOS elements of the process manifest */
    if (RtlQueryInformationActivationContext(RTL_QUERY_ACTIVATION_CONTEXT_FLAG_NO_ADDREF,
                                             NULL,
                                             NULL,
                                             CompatibilityInformationInActivationContext,
                                             NULL,
                                             0,
                                             &Size) == STATUS_BUFFER_TOO_SMALL && Size)
    {
        Compat = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    }

    if (Compat &&
        NT_SUCCESS(RtlQueryInformationActivationContext(RTL_QUERY_ACTIVATION_CONTEXT_FLAG_NO_ADDREF,
                                                        NULL,
                                                        NULL,
                                                        CompatibilityInformationInActivationContext,
                                                        Compat,
                                                        Size,
                                                        &Size)))
    {
        /* The newest declared version the system knows wins */
        for (i = Newest; i >= 0 && Version == &BasepWin8Version; i--)
        {
            for (n = 0; n < Compat->ElementCount; n++)
            {
                if (Compat->Elements[n].Type != ACTCTX_COMPATIBILITY_ELEMENT_TYPE_OS)
                    continue;

                HasOsElements = TRUE;
                if (IsEqualGUID(&Compat->Elements[n].Id, BasepCompatVersions[i].Guid))
                {
                    Version = (i == Newest) ? NULL : &BasepCompatVersions[i].Version;
                    break;
                }
            }
        }
    }

    if (Compat)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Compat);

    /* Without any supportedOS element, Windows 10 believes the PE header */
    if (!HasOsElements && Real->dwMajorVersion >= 10 &&
        (NtHeaders = RtlImageNtHeader(NtCurrentPeb()->ImageBaseAddress)))
    {
        USHORT PeMajor = NtHeaders->OptionalHeader.MajorOperatingSystemVersion;
        USHORT PeMinor = NtHeaders->OptionalHeader.MinorOperatingSystemVersion;

        if (PeMajor >= 10)
            Version = NULL;
        else if (PeMajor > 6 || (PeMajor == 6 && PeMinor >= 3))
            Version = &BasepWin81Version;
    }

Done:
    if (Version)
    {
        BasepAppVersion = *Version;
        InterlockedExchange(&BasepAppVersionState, 2);
        return &BasepAppVersion;
    }

    InterlockedExchange(&BasepAppVersionState, 1);
    return NULL;
}

/*
 * @implemented
 */
DWORD
WINAPI
GetVersion(VOID)
{
    OSVERSIONINFOW VersionInformation;

    VersionInformation.dwOSVersionInfoSize = sizeof(VersionInformation);
    if (!GetVersionExW(&VersionInformation))
        return 0;

    return (DWORD)( ((VersionInformation.dwPlatformId ^ 2) << 30) |
                    (LOWORD(VersionInformation.dwBuildNumber) << 16) |
                    (VersionInformation.dwMinorVersion << 8) |
                     VersionInformation.dwMajorVersion );
}

/*
 * @implemented
 */
BOOL
WINAPI
GetVersionExW(IN LPOSVERSIONINFOW lpVersionInformation)
{
    NTSTATUS Status;
    LPOSVERSIONINFOEXW lpVersionInformationEx;
    const BASEP_VERSION *AppVersion;

    if ((lpVersionInformation->dwOSVersionInfoSize != sizeof(OSVERSIONINFOW)) &&
        (lpVersionInformation->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXW)))
    {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    Status = RtlGetVersion((PRTL_OSVERSIONINFOW)lpVersionInformation);
    if (Status == STATUS_SUCCESS)
    {
        AppVersion = BasepGetAppVersion((PRTL_OSVERSIONINFOW)lpVersionInformation);
        if (AppVersion)
        {
            lpVersionInformation->dwMajorVersion = AppVersion->Major;
            lpVersionInformation->dwMinorVersion = AppVersion->Minor;
            lpVersionInformation->dwBuildNumber = AppVersion->Build;
        }

        if (lpVersionInformation->dwOSVersionInfoSize == sizeof(OSVERSIONINFOEXW))
        {
            lpVersionInformationEx = (PVOID)lpVersionInformation;
            lpVersionInformationEx->wReserved = 0;
        }

        return TRUE;
    }

    return FALSE;
}


/*
 * @implemented
 */
BOOL
WINAPI
GetVersionExA(IN LPOSVERSIONINFOA lpVersionInformation)
{
    OSVERSIONINFOEXW VersionInformation;
    LPOSVERSIONINFOEXA lpVersionInformationEx;
    UNICODE_STRING CsdVersionW;
    NTSTATUS Status;
    ANSI_STRING CsdVersionA;

    if ((lpVersionInformation->dwOSVersionInfoSize != sizeof(OSVERSIONINFOA)) &&
        (lpVersionInformation->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXA)))
    {
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    VersionInformation.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEXW);

    if (!GetVersionExW((LPOSVERSIONINFOW)&VersionInformation)) return FALSE;

    /* Copy back fields that match both supported structures */
    lpVersionInformation->dwMajorVersion = VersionInformation.dwMajorVersion;
    lpVersionInformation->dwMinorVersion = VersionInformation.dwMinorVersion;
    lpVersionInformation->dwBuildNumber = VersionInformation.dwBuildNumber;
    lpVersionInformation->dwPlatformId = VersionInformation.dwPlatformId;

    if (lpVersionInformation->dwOSVersionInfoSize == sizeof(OSVERSIONINFOEXA))
    {
        lpVersionInformationEx = (PVOID)lpVersionInformation;
        lpVersionInformationEx->wServicePackMajor = VersionInformation.wServicePackMajor;
        lpVersionInformationEx->wServicePackMinor = VersionInformation.wServicePackMinor;
        lpVersionInformationEx->wSuiteMask = VersionInformation.wSuiteMask;
        lpVersionInformationEx->wProductType = VersionInformation.wProductType;
        lpVersionInformationEx->wReserved = VersionInformation.wReserved;
    }

    /* Convert the CSD string */
    RtlInitEmptyAnsiString(&CsdVersionA,
                           lpVersionInformation->szCSDVersion,
                           sizeof(lpVersionInformation->szCSDVersion));
    RtlInitUnicodeString(&CsdVersionW, VersionInformation.szCSDVersion);
    Status = RtlUnicodeStringToAnsiString(&CsdVersionA, &CsdVersionW, FALSE);
    return (NT_SUCCESS(Status));
}

/*
 * @implemented
 */
BOOL
WINAPI
VerifyVersionInfoW(IN LPOSVERSIONINFOEXW lpVersionInformation,
                   IN DWORD dwTypeMask,
                   IN DWORDLONG dwlConditionMask)
{
    NTSTATUS Status;

    Status = RtlVerifyVersionInfo((PRTL_OSVERSIONINFOEXW)lpVersionInformation,
                                  dwTypeMask,
                                  dwlConditionMask);
    switch (Status)
    {
        case STATUS_INVALID_PARAMETER:
            SetLastError(ERROR_BAD_ARGUMENTS);
            return FALSE;

        case STATUS_REVISION_MISMATCH:
            if (lpVersionInformation)
            {
                DPRINT1("VerifyVersionInfo -- Version mismatch(%d.%d.%d:%d)\n",
                        (dwTypeMask & VER_MAJORVERSION) ? lpVersionInformation->dwMajorVersion : -1,
                        (dwTypeMask & VER_MINORVERSION) ? lpVersionInformation->dwMinorVersion : -1,
                        (dwTypeMask & VER_BUILDNUMBER) ? lpVersionInformation->dwBuildNumber : -1,
                        (dwTypeMask & VER_PLATFORMID) ? lpVersionInformation->dwPlatformId : -1);
            }
            else
            {
                DPRINT1("VerifyVersionInfo -- Version mismatch(NULL)\n");
            }
            SetLastError(ERROR_OLD_WIN_VERSION);
            return FALSE;

        default:
            /* RtlVerifyVersionInfo shouldn't report any other failure code! */
            ASSERT(NT_SUCCESS(Status));
            return TRUE;
    }
}
