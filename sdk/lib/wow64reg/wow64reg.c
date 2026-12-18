/*
 * PROJECT:     ReactOS WoW64 registry redirector
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     Map a registry key name to the 32-bit or 64-bit registry view
 * COPYRIGHT:   Copyright 2026 Kreijstal
 *
 * Windows keeps the 32-bit registry view of HKLM\Software in
 * HKLM\Software\Wow6432Node, and that of the COM class keys (CLSID,
 * Interface, ...) in <Classes>\Wow6432Node. wow64.dll rewrites the names a
 * 32-bit process opens keys by, and kernelbase does the same for a 64-bit
 * process that asks for KEY_WOW64_32KEY. Both use this code.
 *
 * The behaviour follows advapi32_winetest registry test_redirection:
 *  - KEY_WOW64_64KEY opens the name as given.
 *  - KEY_WOW64_32KEY, or no flag in a 32-bit process, opens the 32-bit view:
 *    the name (root key path included) is first reduced to its logical form
 *    (one Wow6432Node directly below a redirection point is dropped), then
 *    Wow6432Node is inserted below each redirection point whose child is
 *    redirected. HKLM\Software itself maps to HKLM\Software\Wow6432Node.
 *  - Without a flag, a 32-bit process opening below a root key that is in the
 *    64-bit view of a redirected tree (it was opened with KEY_WOW64_64KEY)
 *    stays in that view.
 * Shared keys (documented list, Windows 7 and later) are never redirected.
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winnt.h>
#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/rtlfuncs.h>

#include "wow64reg.h"

static const WCHAR Wow6432NodeName[] = L"Wow6432Node";

/* Children of <Classes> that have a 32-bit view; all others are shared. */
static PCWSTR const RedirectedClasses[] =
{
    L"CLSID",
    L"DirectShow",
    L"Interface",
    L"Media Type",
    L"MediaFoundation",
};

/* Keys below HKLM\Software that both views share. */
static PCWSTR const SharedSoftwareKeys[] =
{
    L"Microsoft\\COM3",
    L"Microsoft\\Cryptography\\Calais\\Current",
    L"Microsoft\\Cryptography\\Calais\\Readers",
    L"Microsoft\\Cryptography\\Services",
    L"Microsoft\\CTF\\SystemShared",
    L"Microsoft\\CTF\\TIP",
    L"Microsoft\\DFS",
    L"Microsoft\\Driver Signing",
    L"Microsoft\\EnterpriseCertificates",
    L"Microsoft\\EventSystem",
    L"Microsoft\\MSMQ",
    L"Microsoft\\Non-Driver Signing",
    L"Microsoft\\Notepad\\DefaultFonts",
    L"Microsoft\\OLE",
    L"Microsoft\\RAS",
    L"Microsoft\\RPC",
    L"Microsoft\\Shared Tools\\MSInfo",
    L"Microsoft\\SystemCertificates",
    L"Microsoft\\TermServLicensing",
    L"Microsoft\\Transaction Server",
    L"Microsoft\\Windows\\CurrentVersion\\App Paths",
    L"Microsoft\\Windows\\CurrentVersion\\Control Panel\\Cursors\\Schemes",
    L"Microsoft\\Windows\\CurrentVersion\\Explorer\\AutoplayHandlers",
    L"Microsoft\\Windows\\CurrentVersion\\Explorer\\DriveIcons",
    L"Microsoft\\Windows\\CurrentVersion\\Explorer\\KindMap",
    L"Microsoft\\Windows\\CurrentVersion\\Group Policy",
    L"Microsoft\\Windows\\CurrentVersion\\Policies",
    L"Microsoft\\Windows\\CurrentVersion\\PreviewHandlers",
    L"Microsoft\\Windows\\CurrentVersion\\Setup",
    L"Microsoft\\Windows\\CurrentVersion\\Telephony\\Locations",
    L"Microsoft\\Windows NT\\CurrentVersion\\Console",
    L"Microsoft\\Windows NT\\CurrentVersion\\FontDpi",
    L"Microsoft\\Windows NT\\CurrentVersion\\FontLink",
    L"Microsoft\\Windows NT\\CurrentVersion\\FontMapper",
    L"Microsoft\\Windows NT\\CurrentVersion\\Fonts",
    L"Microsoft\\Windows NT\\CurrentVersion\\FontSubstitutes",
    L"Microsoft\\Windows NT\\CurrentVersion\\Gre_Initialize",
    L"Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options",
    L"Microsoft\\Windows NT\\CurrentVersion\\LanguagePack",
    L"Microsoft\\Windows NT\\CurrentVersion\\NetworkCards",
    L"Microsoft\\Windows NT\\CurrentVersion\\Perflib",
    L"Microsoft\\Windows NT\\CurrentVersion\\Ports",
    L"Microsoft\\Windows NT\\CurrentVersion\\Print",
    L"Microsoft\\Windows NT\\CurrentVersion\\ProfileList",
    L"Microsoft\\Windows NT\\CurrentVersion\\Time Zones",
    L"Policies",
    L"RegisteredApplications",
};

static
BOOLEAN
CompIs(
    _In_ PCUNICODE_STRING Comp,
    _In_ PCWSTR Name,
    _In_ SIZE_T Chars)
{
    UNICODE_STRING Str;

    Str.Buffer = (PWSTR)Name;
    Str.Length = Str.MaximumLength = (USHORT)(Chars * sizeof(WCHAR));
    return RtlEqualUnicodeString(Comp, &Str, TRUE);
}

#define COMP_IS(Comp, Literal) CompIs((Comp), (Literal), ARRAYSIZE(Literal) - 1)

static
BOOLEAN
CompEndsWith(
    _In_ PCUNICODE_STRING Comp,
    _In_ PCWSTR Suffix,
    _In_ SIZE_T Chars)
{
    UNICODE_STRING Tail;

    if (Comp->Length < Chars * sizeof(WCHAR))
        return FALSE;
    Tail.Buffer = Comp->Buffer + Comp->Length / sizeof(WCHAR) - Chars;
    Tail.Length = Tail.MaximumLength = (USHORT)(Chars * sizeof(WCHAR));
    return CompIs(&Tail, Suffix, Chars);
}

/* The first Count components are \REGISTRY\MACHINE\SOFTWARE. */
static
BOOLEAN
IsSoftwareRoot(
    _In_ const UNICODE_STRING *C,
    _In_ ULONG Count)
{
    return Count == 3 &&
           COMP_IS(&C[0], L"REGISTRY") &&
           COMP_IS(&C[1], L"MACHINE") &&
           COMP_IS(&C[2], L"SOFTWARE");
}

/* The first Count components are a classes root. */
static
BOOLEAN
IsClassesRoot(
    _In_ const UNICODE_STRING *C,
    _In_ ULONG Count)
{
    if (Count < 3 || !COMP_IS(&C[0], L"REGISTRY"))
        return FALSE;

    /* \REGISTRY\MACHINE\SOFTWARE\Classes */
    if (Count == 4)
        return IsSoftwareRoot(C, 3) && COMP_IS(&C[3], L"Classes");

    if (!COMP_IS(&C[1], L"USER"))
        return FALSE;

    /* \REGISTRY\USER\<sid>_Classes */
    if (Count == 3)
        return CompEndsWith(&C[2], L"_Classes", 8);

    /* \REGISTRY\USER\<sid>\SOFTWARE\Classes */
    return Count == 5 && COMP_IS(&C[3], L"SOFTWARE") && COMP_IS(&C[4], L"Classes");
}

/* Does the backslash-separated Entry match C[Index], C[Index + 1], ...? */
static
BOOLEAN
MatchesEntry(
    _In_ PCWSTR Entry,
    _In_ const UNICODE_STRING *C,
    _In_ ULONG Index,
    _In_ ULONG Count)
{
    while (*Entry)
    {
        PCWSTR End = Entry;

        while (*End && *End != L'\\')
            End++;
        if (Index >= Count || !CompIs(&C[Index], Entry, End - Entry))
            return FALSE;
        Index++;
        Entry = *End ? End + 1 : End;
    }
    return TRUE;
}

/*
 * Is the child C[Index] of the redirection point C[0..Index) redirected?
 * C is a logical name.
 */
static
BOOLEAN
IsRedirectedChild(
    _In_ const UNICODE_STRING *C,
    _In_ ULONG Index,
    _In_ ULONG Count)
{
    ULONG i;

    if (IsSoftwareRoot(C, Index))
    {
        if (COMP_IS(&C[Index], L"Classes"))
            return FALSE;
        for (i = 0; i < ARRAYSIZE(SharedSoftwareKeys); i++)
        {
            if (MatchesEntry(SharedSoftwareKeys[i], C, Index, Count))
                return FALSE;
        }
        return TRUE;
    }

    if (IsClassesRoot(C, Index))
    {
        for (i = 0; i < ARRAYSIZE(RedirectedClasses); i++)
        {
            if (MatchesEntry(RedirectedClasses[i], C, Index, Index + 1))
                return TRUE;
        }
    }

    return FALSE;
}

/*
 * Drop one Wow6432Node directly below each redirection point, except a
 * classes root's own Wow6432Node: Software\Classes\Wow6432Node names the
 * 32-bit classes in both views, while Software\Classes\Wow6432Node\Wine
 * is Software\Classes\Wine, as on Windows (advapi32_winetest registry
 * test_redirection).
 */
static
ULONG
ToLogical(
    _In_ const UNICODE_STRING *In,
    _In_ ULONG Count,
    _Out_ UNICODE_STRING *Out)
{
    ULONG i, n = 0, Skipped = MAXULONG;

    for (i = 0; i < Count; i++)
    {
        if (Skipped != n &&
            COMP_IS(&In[i], Wow6432NodeName) &&
            (IsSoftwareRoot(Out, n) || (IsClassesRoot(Out, n) && i + 1 < Count)))
        {
            Skipped = n;
            continue;
        }
        Out[n++] = In[i];
    }
    return n;
}

/* Insert Wow6432Node below each redirection point whose child is redirected. */
static
ULONG
To32BitView(
    _In_ const UNICODE_STRING *In,
    _In_ ULONG Count,
    _Out_ UNICODE_STRING *Out)
{
    ULONG i, n = 0;

    for (i = 0; i < Count; i++)
    {
        if (i > 0 && IsRedirectedChild(In, i, Count))
            RtlInitUnicodeString(&Out[n++], Wow6432NodeName);
        Out[n++] = In[i];
    }

    /* HKLM\Software itself opens as its 32-bit view */
    if (IsSoftwareRoot(In, Count))
        RtlInitUnicodeString(&Out[n++], Wow6432NodeName);

    return n;
}

static
ULONG
Split(
    _In_ PCWSTR Buffer,
    _In_ SIZE_T Chars,
    _Out_ UNICODE_STRING *Out)
{
    ULONG n = 0;
    SIZE_T i = 0, Start;

    while (i < Chars)
    {
        while (i < Chars && Buffer[i] == L'\\')
            i++;
        Start = i;
        while (i < Chars && Buffer[i] != L'\\')
            i++;
        if (i > Start)
        {
            Out[n].Buffer = (PWSTR)&Buffer[Start];
            Out[n].Length = Out[n].MaximumLength = (USHORT)((i - Start) * sizeof(WCHAR));
            n++;
        }
    }
    return n;
}

static
PKEY_NAME_INFORMATION
QueryKeyName(
    _In_ HANDLE Key)
{
    PKEY_NAME_INFORMATION Info = NULL;
    ULONG Size = 256, Needed;
    NTSTATUS Status;

    for (;;)
    {
        Info = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
        if (!Info)
            return NULL;
        Status = NtQueryKey(Key, KeyNameInformation, Info, Size, &Needed);
        if (NT_SUCCESS(Status))
            return Info;
        RtlFreeHeap(RtlGetProcessHeap(), 0, Info);
        if ((Status != STATUS_BUFFER_OVERFLOW && Status != STATUS_BUFFER_TOO_SMALL) ||
            Needed <= Size)
        {
            return NULL;
        }
        Size = Needed;
    }
}

static
BOOLEAN
SameNames(
    _In_ const UNICODE_STRING *A,
    _In_ ULONG CountA,
    _In_ const UNICODE_STRING *B,
    _In_ ULONG CountB)
{
    ULONG i;

    if (CountA != CountB)
        return FALSE;
    for (i = 0; i < CountA; i++)
    {
        if (!RtlEqualUnicodeString(&A[i], &B[i], TRUE))
            return FALSE;
    }
    return TRUE;
}

BOOLEAN
NTAPI
Wow64RegRedirectKey(
    _In_ POBJECT_ATTRIBUTES ObjectAttributes,
    _In_ ACCESS_MASK Access,
    _In_ BOOLEAN Wow64Process,
    _Out_ POBJECT_ATTRIBUTES Redirected,
    _Out_ PUNICODE_STRING Name)
{
    PKEY_NAME_INFORMATION RootName = NULL;
    PCUNICODE_STRING ObjectName;
    UNICODE_STRING *Full = NULL, *Logical, *View, *RootView;
    ULONG RootChars = 0, MaxComps, nFull, nRoot = 0, nLogical, nView, i;
    SIZE_T NameChars, Bytes;
    BOOLEAN Done = FALSE;
    PWSTR Out;

    RtlZeroMemory(Name, sizeof(*Name));

    if (Access & KEY_WOW64_64KEY)
        return FALSE;
    if (!(Access & KEY_WOW64_32KEY) && !Wow64Process)
        return FALSE;
    if (!ObjectAttributes)
        return FALSE;

    ObjectName = ObjectAttributes->ObjectName;
    NameChars = ObjectName ? ObjectName->Length / sizeof(WCHAR) : 0;

    if (ObjectAttributes->RootDirectory)
    {
        RootName = QueryKeyName(ObjectAttributes->RootDirectory);
        if (!RootName)
            return FALSE;
        RootChars = RootName->NameLength / sizeof(WCHAR);
    }
    else if (!NameChars || ObjectName->Buffer[0] != L'\\')
    {
        return FALSE;
    }

    /* Every component is at least one character and one separator */
    MaxComps = (ULONG)((RootChars + NameChars) / 2 + 2);
    Bytes = (SIZE_T)MaxComps * 4 * sizeof(UNICODE_STRING) + 8 * sizeof(UNICODE_STRING);
    Full = RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
    if (!Full)
        goto Exit;
    Logical = Full + MaxComps;
    View = Logical + MaxComps;
    RootView = View + MaxComps + 4;

    if (RootName)
        nRoot = Split(RootName->Name, RootChars, Full);
    nFull = nRoot;
    if (NameChars)
        nFull += Split(ObjectName->Buffer, NameChars, Full + nRoot);

    if (nFull < 3 || !COMP_IS(&Full[0], L"REGISTRY"))
        goto Exit;

    /*
     * Without a flag, a 32-bit process stays in the view of its root key
     * when that key is the 64-bit form of a redirected key.
     */
    if (!(Access & KEY_WOW64_32KEY) && nRoot)
    {
        if (ToLogical(Full, nRoot, Logical) == nRoot &&
            To32BitView(Full, nRoot, RootView) != nRoot)
        {
            goto Exit;
        }
    }

    nLogical = ToLogical(Full, nFull, Logical);
    nView = To32BitView(Logical, nLogical, View);
    if (SameNames(View, nView, Full, nFull))
        goto Exit;

    Bytes = sizeof(WCHAR);
    for (i = 0; i < nView; i++)
        Bytes += sizeof(WCHAR) + View[i].Length;
    if (Bytes > UNICODE_STRING_MAX_BYTES)
        goto Exit;

    Out = RtlAllocateHeap(RtlGetProcessHeap(), 0, Bytes);
    if (!Out)
        goto Exit;
    Name->Buffer = Out;
    Name->MaximumLength = (USHORT)Bytes;
    for (i = 0; i < nView; i++)
    {
        *Out++ = L'\\';
        RtlCopyMemory(Out, View[i].Buffer, View[i].Length);
        Out += View[i].Length / sizeof(WCHAR);
    }
    *Out = UNICODE_NULL;
    Name->Length = (USHORT)((Out - Name->Buffer) * sizeof(WCHAR));

    InitializeObjectAttributes(Redirected,
                               Name,
                               ObjectAttributes->Attributes,
                               NULL,
                               ObjectAttributes->SecurityDescriptor);
    Redirected->SecurityQualityOfService = ObjectAttributes->SecurityQualityOfService;
    Done = TRUE;

Exit:
    if (Full)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Full);
    if (RootName)
        RtlFreeHeap(RtlGetProcessHeap(), 0, RootName);
    return Done;
}

VOID
NTAPI
Wow64RegFreeRedirection(
    _Inout_ PUNICODE_STRING Name)
{
    if (Name->Buffer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Name->Buffer);
    RtlZeroMemory(Name, sizeof(*Name));
}
