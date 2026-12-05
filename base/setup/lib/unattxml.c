/*
 * PROJECT:     ReactOS Setup Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows (Vista+) answer file (unattend.xml) support
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/* INCLUDES *****************************************************************/

#include <stdlib.h>

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>

#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/ldrfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/umfuncs.h>

#include <ntstrsafe.h>

#include "unattxml.h"

#define NDEBUG
#include <debug.h>

/* Win32 drive types (winbase.h) */
#ifndef DRIVE_REMOVABLE
#define DRIVE_REMOVABLE 2
#endif
#ifndef DRIVE_CDROM
#define DRIVE_CDROM     5
#endif

#define UNATTEND_MAX_FILE_SIZE  (16 * 1024 * 1024)

/* GLOBALS ******************************************************************/

static const PCWSTR UnattendPassNames[UnattendPassMax] =
{
    L"windowsPE",
    L"offlineServicing",
    L"generalize",
    L"specialize",
    L"auditSystem",
    L"auditUser",
    L"oobeSystem"
};

static const PCWSTR ComponentSetup        = L"Microsoft-Windows-Setup";
static const PCWSTR ComponentIntlWinPE    = L"Microsoft-Windows-International-Core-WinPE";
static const PCWSTR ComponentShellSetup   = L"Microsoft-Windows-Shell-Setup";
static const PCWSTR ComponentDeployment   = L"Microsoft-Windows-Deployment";

/* HELPERS ******************************************************************/

static PVOID
UnattendAlloc(
    _In_ SIZE_T Size)
{
    return RtlAllocateHeap(RtlGetProcessHeap(), HEAP_ZERO_MEMORY, Size);
}

static VOID
UnattendFree(
    _In_opt_ PVOID Pointer)
{
    if (Pointer)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Pointer);
}

static VOID
UnattendFreePassword(
    _In_opt_ PWSTR Password)
{
    if (Password)
    {
        RtlSecureZeroMemory(Password, wcslen(Password) * sizeof(WCHAR));
        UnattendFree(Password);
    }
}

static PWSTR
UnattendDupString(
    _In_opt_ PCWSTR String)
{
    PWSTR Copy;
    SIZE_T cb;

    if (!String)
        return NULL;

    cb = (wcslen(String) + 1) * sizeof(WCHAR);
    Copy = UnattendAlloc(cb);
    if (Copy)
        RtlCopyMemory(Copy, String, cb);
    return Copy;
}

/* Replace *Field by a copy of Value, if Value is specified */
static VOID
UnattendSetString(
    _Inout_ PWSTR* Field,
    _In_opt_ PCWSTR Value)
{
    if (!Value)
        return;
    UnattendFree(*Field);
    *Field = UnattendDupString(Value);
}

static VOID
UnattendCopyText(
    _Out_writes_z_(cch) PWSTR Buffer,
    _In_ SIZE_T cch,
    _In_opt_ PCWSTR Value)
{
    if (Value)
        RtlStringCchCopyW(Buffer, cch, Value);
}

static VOID
UnattendFreeCommands(
    _Inout_ PUNATTEND_COMMAND Commands,
    _Inout_ PULONG Count)
{
    ULONG i;

    for (i = 0; i < *Count; i++)
        UnattendFree(Commands[i].CommandLine);
    RtlZeroMemory(Commands, *Count * sizeof(*Commands));
    *Count = 0;
}

/* Keep lists sorted by Order; equal orders keep the document order */
static ULONG
UnattendInsertPosition(
    _In_reads_bytes_(Count * ElementSize) const VOID* Array,
    _In_ ULONG Count,
    _In_ SIZE_T ElementSize,
    _In_ ULONG Order)
{
    ULONG i;

    /* The Order member is the first one of every sorted element */
    for (i = Count; i > 0; i--)
    {
        if (*(const ULONG*)((const UCHAR*)Array + (i - 1) * ElementSize) <= Order)
            break;
    }
    return i;
}

#define UNATTEND_INSERT(Array, Count, Max, Order) \
    UnattendInsertSlot((Array), &(Count), (Max), sizeof(*(Array)), (Order))

static PVOID
UnattendInsertSlot(
    _Inout_ PVOID Array,
    _Inout_ PULONG Count,
    _In_ ULONG Max,
    _In_ SIZE_T ElementSize,
    _In_ ULONG Order)
{
    ULONG Position;
    PUCHAR Slot;

    if (*Count >= Max)
    {
        DPRINT1("Answer file list too long, ignoring entries after %lu\n", Max);
        return NULL;
    }

    Position = UnattendInsertPosition(Array, *Count, ElementSize, Order);
    Slot = (PUCHAR)Array + Position * ElementSize;
    RtlMoveMemory(Slot + ElementSize, Slot, (*Count - Position) * ElementSize);
    RtlZeroMemory(Slot, ElementSize);
    *(PULONG)Slot = Order;
    (*Count)++;
    return Slot;
}

/* List items carry a wcm:action attribute; "remove" deletes an item that a
 * previous configuration set added, so there is nothing to apply for it. */
static BOOLEAN
UnattendIsRemovedItem(
    _In_ PXML_NODE Node)
{
    PCWSTR Action = XmlGetAttribute(Node, L"action");
    return (Action && _wcsicmp(Action, L"remove") == 0);
}

/* FUNCTIONS ****************************************************************/

PCWSTR
UnattendGetPassName(
    _In_ UNATTEND_PASS Pass)
{
    return (Pass < UnattendPassMax) ? UnattendPassNames[Pass] : L"";
}

PCWSTR
UnattendGetNativeArchitecture(VOID)
{
#if defined(_M_IX86)
    return L"x86";
#elif defined(_M_AMD64)
    return L"amd64";
#elif defined(_M_ARM64)
    return L"arm64";
#elif defined(_M_ARM)
    return L"arm";
#else
    return L"";
#endif
}

static PXML_NODE
UnattendGetSettings(
    _In_ PXML_NODE Root,
    _In_ UNATTEND_PASS Pass,
    _In_opt_ PXML_NODE Previous)
{
    PXML_NODE Settings;
    PCWSTR PassName = UnattendGetPassName(Pass);

    if (Previous)
        Settings = XmlGetNextSibling(Previous, L"settings");
    else
        Settings = XmlGetChild(Root, L"settings");

    for (; Settings; Settings = XmlGetNextSibling(Settings, L"settings"))
    {
        PCWSTR Value = XmlGetAttribute(Settings, L"pass");
        if (Value && wcscmp(Value, PassName) == 0)
            return Settings;
    }
    return NULL;
}

PXML_NODE
UnattendGetComponent(
    _In_ PXML_NODE Root,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _In_opt_ PCWSTR ComponentName,
    _In_opt_ PXML_NODE Previous)
{
    PXML_NODE Settings, Component;

    if (!Root || wcscmp(Root->LocalName, L"unattend") != 0)
        return NULL;

    if (Previous)
    {
        Settings = Previous->Parent;
        Component = XmlGetNextSibling(Previous, L"component");
    }
    else
    {
        Settings = UnattendGetSettings(Root, Pass, NULL);
        Component = XmlGetChild(Settings, L"component");
    }

    while (Settings)
    {
        for (; Component; Component = XmlGetNextSibling(Component, L"component"))
        {
            PCWSTR Value;

            if (ComponentName)
            {
                Value = XmlGetAttribute(Component, L"name");
                if (!Value || _wcsicmp(Value, ComponentName) != 0)
                    continue;
            }

            /* A component for another architecture does not apply */
            Value = XmlGetAttribute(Component, L"processorArchitecture");
            if (Value && _wcsicmp(Value, Architecture) != 0)
            {
                DPRINT("Ignoring %S component for architecture %S\n",
                       XmlGetAttribute(Component, L"name"), Value);
                continue;
            }

            return Component;
        }

        Settings = UnattendGetSettings(Root, Pass, Settings);
        Component = XmlGetChild(Settings, L"component");
    }

    return NULL;
}

BOOLEAN
UnattendHasPass(
    _In_ PXML_NODE Root,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture)
{
    return (UnattendGetComponent(Root, Pass, Architecture, NULL, NULL) != NULL);
}

BOOLEAN
UnattendParseBoolean(
    _In_opt_ PCWSTR Text,
    _Out_ PBOOLEAN Value)
{
    *Value = FALSE;
    if (!Text)
        return FALSE;

    /* xs:boolean */
    if (_wcsicmp(Text, L"true") == 0 || wcscmp(Text, L"1") == 0)
    {
        *Value = TRUE;
        return TRUE;
    }
    if (_wcsicmp(Text, L"false") == 0 || wcscmp(Text, L"0") == 0)
        return TRUE;

    return FALSE;
}

BOOLEAN
UnattendParseUlong(
    _In_opt_ PCWSTR Text,
    _Out_ PULONG Value)
{
    ULONGLONG Result = 0;

    *Value = 0;
    if (!Text || !*Text)
        return FALSE;

    for (; *Text; Text++)
    {
        if (*Text < L'0' || *Text > L'9')
            return FALSE;
        Result = Result * 10 + (*Text - L'0');
        if (Result > MAXULONG)
            return FALSE;
    }

    *Value = (ULONG)Result;
    return TRUE;
}

static INT
UnattendBase64Value(
    _In_ WCHAR Char)
{
    if (Char >= L'A' && Char <= L'Z') return Char - L'A';
    if (Char >= L'a' && Char <= L'z') return Char - L'a' + 26;
    if (Char >= L'0' && Char <= L'9') return Char - L'0' + 52;
    if (Char == L'+') return 62;
    if (Char == L'/') return 63;
    return -1;
}

BOOLEAN
UnattendDecodeHiddenPassword(
    _In_ PCWSTR Encoded,
    _In_ PCWSTR Suffix,
    _Out_writes_z_(cchPassword) PWSTR Password,
    _In_ SIZE_T cchPassword)
{
    PUCHAR Bytes;
    SIZE_T cbAlloc = wcslen(Encoded) + 1, cb = 0, cch, cchSuffix, i;
    ULONG Accumulator = 0, Bits = 0;
    BOOLEAN Padding = FALSE, Success = FALSE;
    PCWSTR p;

    if (cchPassword == 0)
        return FALSE;
    *Password = UNICODE_NULL;

    Bytes = UnattendAlloc(cbAlloc);
    if (!Bytes)
        return FALSE;

    for (p = Encoded; *p; p++)
    {
        INT Value;

        if (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n')
            continue;
        if (*p == L'=')
        {
            Padding = TRUE;
            continue;
        }
        /* Nothing but padding may follow the padding */
        if (Padding)
            goto Quit;

        Value = UnattendBase64Value(*p);
        if (Value < 0)
            goto Quit;

        Accumulator = (Accumulator << 6) | (ULONG)Value;
        Bits += 6;
        if (Bits >= 8)
        {
            Bits -= 8;
            Bytes[cb++] = (UCHAR)(Accumulator >> Bits);
        }
    }

    /* The decoded data is an UTF-16LE string. The trailing padding may be
     * omitted, as in the examples of the Unattended Setup Reference. */
    if (cb % sizeof(WCHAR))
        goto Quit;
    cch = cb / sizeof(WCHAR);

    /* Strip the element name that Windows SIM appends before encoding */
    cchSuffix = wcslen(Suffix);
    if (cch >= cchSuffix)
    {
        BOOLEAN Match = TRUE;

        for (i = 0; i < cchSuffix; i++)
        {
            WCHAR c = (WCHAR)(Bytes[(cch - cchSuffix + i) * 2] |
                              (Bytes[(cch - cchSuffix + i) * 2 + 1] << 8));
            if (c != Suffix[i])
            {
                Match = FALSE;
                break;
            }
        }
        if (Match)
            cch -= cchSuffix;
    }

    if (cch >= cchPassword)
        goto Quit;

    for (i = 0; i < cch; i++)
        Password[i] = (WCHAR)(Bytes[i * 2] | (Bytes[i * 2 + 1] << 8));
    Password[cch] = UNICODE_NULL;
    Success = TRUE;

Quit:
    RtlSecureZeroMemory(Bytes, cbAlloc);
    UnattendFree(Bytes);
    if (!Success)
        *Password = UNICODE_NULL;
    return Success;
}

PWSTR
UnattendGetPassword(
    _In_ PXML_NODE PasswordNode,
    _In_ PCWSTR Suffix)
{
    PCWSTR Value;
    BOOLEAN PlainText = TRUE;
    PWSTR Password;
    SIZE_T cch;

    Value = XmlGetChildText(PasswordNode, L"Value");
    if (!Value)
        Value = L"";

    /* PlainText defaults to true */
    if (XmlGetChild(PasswordNode, L"PlainText") &&
        !UnattendParseBoolean(XmlGetChildText(PasswordNode, L"PlainText"), &PlainText))
    {
        PlainText = TRUE;
    }

    if (PlainText)
        return UnattendDupString(Value);

    cch = wcslen(Value) + 1;
    Password = UnattendAlloc(cch * sizeof(WCHAR));
    if (!Password)
        return NULL;
    if (!UnattendDecodeHiddenPassword(Value, Suffix, Password, cch))
    {
        DPRINT1("Invalid hidden password in answer file\n");
        UnattendFreePassword(Password);
        return NULL;
    }
    return Password;
}

static PUNATTEND_DISK
UnattendGetDiskEntry(
    _Inout_ PUNATTEND_WINPE_SETTINGS Settings,
    _In_ ULONG DiskID)
{
    ULONG i;

    for (i = 0; i < Settings->DiskCount; i++)
    {
        if (Settings->Disks[i].DiskID == DiskID)
            return &Settings->Disks[i];
    }
    if (Settings->DiskCount >= UNATTEND_MAX_DISKS)
        return NULL;

    Settings->Disks[i].DiskID = DiskID;
    Settings->DiskCount++;
    return &Settings->Disks[i];
}

static VOID
UnattendParseDisk(
    _Inout_ PUNATTEND_WINPE_SETTINGS Settings,
    _In_ PXML_NODE DiskNode)
{
    PUNATTEND_DISK Disk;
    PXML_NODE Node;
    ULONG DiskID, Index;
    BOOLEAN Bool;

    if (!UnattendParseUlong(XmlGetChildText(DiskNode, L"DiskID"), &DiskID))
    {
        DPRINT1("Disk without a valid DiskID, ignored\n");
        return;
    }
    Disk = UnattendGetDiskEntry(Settings, DiskID);
    if (!Disk)
        return;

    if (UnattendParseBoolean(XmlGetChildText(DiskNode, L"WillWipeDisk"), &Bool))
        Disk->WillWipeDisk = Bool;

    Index = 0;
    for (Node = XmlGetChild(XmlGetChild(DiskNode, L"CreatePartitions"), L"CreatePartition");
         Node;
         Node = XmlGetNextSibling(Node, L"CreatePartition"), Index++)
    {
        PUNATTEND_CREATE_PARTITION Create;
        UNATTEND_PARTITION_TYPE Type;
        PCWSTR Value;
        ULONG Order;

        if (UnattendIsRemovedItem(Node))
            continue;

        Value = XmlGetChildText(Node, L"Type");
        if (!Value || _wcsicmp(Value, L"Primary") == 0)
            Type = UnattendPartitionPrimary;
        else if (_wcsicmp(Value, L"Extended") == 0)
            Type = UnattendPartitionExtended;
        else if (_wcsicmp(Value, L"Logical") == 0)
            Type = UnattendPartitionLogical;
        else if (_wcsicmp(Value, L"EFI") == 0)
            Type = UnattendPartitionEFI;
        else if (_wcsicmp(Value, L"MSR") == 0)
            Type = UnattendPartitionMSR;
        else
        {
            DPRINT1("Unknown partition type '%S', ignored\n", Value);
            continue;
        }

        if (!UnattendParseUlong(XmlGetChildText(Node, L"Order"), &Order))
            Order = Index + 1;

        Create = UNATTEND_INSERT(Disk->Create, Disk->CreateCount, UNATTEND_MAX_PARTITIONS, Order);
        if (!Create)
            break;
        Create->Type = Type;
        UnattendParseUlong(XmlGetChildText(Node, L"Size"), &Create->SizeMB);
        if (UnattendParseBoolean(XmlGetChildText(Node, L"Extend"), &Bool))
            Create->Extend = Bool;
    }

    Index = 0;
    for (Node = XmlGetChild(XmlGetChild(DiskNode, L"ModifyPartitions"), L"ModifyPartition");
         Node;
         Node = XmlGetNextSibling(Node, L"ModifyPartition"), Index++)
    {
        PUNATTEND_MODIFY_PARTITION Modify;
        PCWSTR Value;
        ULONG Order, PartitionID;

        if (UnattendIsRemovedItem(Node))
            continue;

        if (!UnattendParseUlong(XmlGetChildText(Node, L"PartitionID"), &PartitionID) ||
            PartitionID == 0)
        {
            DPRINT1("ModifyPartition without a valid PartitionID, ignored\n");
            continue;
        }
        if (!UnattendParseUlong(XmlGetChildText(Node, L"Order"), &Order))
            Order = Index + 1;

        Modify = UNATTEND_INSERT(Disk->Modify, Disk->ModifyCount, UNATTEND_MAX_PARTITIONS, Order);
        if (!Modify)
            break;
        Modify->PartitionID = PartitionID;

        if (UnattendParseBoolean(XmlGetChildText(Node, L"Active"), &Bool))
        {
            Modify->ActiveSpecified = TRUE;
            Modify->Active = Bool;
        }
        if (UnattendParseBoolean(XmlGetChildText(Node, L"Extend"), &Bool))
            Modify->Extend = Bool;

        UnattendCopyText(Modify->Format, _countof(Modify->Format), XmlGetChildText(Node, L"Format"));
        UnattendCopyText(Modify->Label, _countof(Modify->Label), XmlGetChildText(Node, L"Label"));

        Value = XmlGetChildText(Node, L"Letter");
        if (Value && ((*Value >= L'A' && *Value <= L'Z') || (*Value >= L'a' && *Value <= L'z')))
            Modify->Letter = (*Value & ~0x20);
    }
}

NTSTATUS
UnattendGetWindowsPESettings(
    _In_ PXML_NODE Root,
    _In_ PCWSTR Architecture,
    _Out_ PUNATTEND_WINPE_SETTINGS Settings)
{
    PXML_NODE Component, Node;

    RtlZeroMemory(Settings, sizeof(*Settings));

    if (!UnattendHasPass(Root, UnattendPassWindowsPE, Architecture))
        return STATUS_NOT_FOUND;

    for (Component = UnattendGetComponent(Root, UnattendPassWindowsPE, Architecture, ComponentSetup, NULL);
         Component;
         Component = UnattendGetComponent(Root, UnattendPassWindowsPE, Architecture, ComponentSetup, Component))
    {
        PXML_NODE OSImage;
        BOOLEAN Bool;

        for (Node = XmlGetChild(XmlGetChild(Component, L"DiskConfiguration"), L"Disk");
             Node;
             Node = XmlGetNextSibling(Node, L"Disk"))
        {
            if (!UnattendIsRemovedItem(Node))
                UnattendParseDisk(Settings, Node);
        }

        OSImage = XmlGetChild(XmlGetChild(Component, L"ImageInstall"), L"OSImage");
        Node = XmlGetChild(OSImage, L"InstallTo");
        if (Node &&
            UnattendParseUlong(XmlGetChildText(Node, L"DiskID"), &Settings->InstallToDiskID) &&
            UnattendParseUlong(XmlGetChildText(Node, L"PartitionID"), &Settings->InstallToPartitionID))
        {
            Settings->InstallToSpecified = TRUE;
        }
        if (UnattendParseBoolean(XmlGetChildText(OSImage, L"InstallToAvailablePartition"), &Bool))
            Settings->InstallToAvailablePartition = Bool;

        /* ProductKey, AcceptEula... have no ReactOS equivalent */
        Node = XmlGetChild(Component, L"UserData");
        UnattendCopyText(Settings->FullName, _countof(Settings->FullName),
                         XmlGetChildText(Node, L"FullName"));
        UnattendCopyText(Settings->Organization, _countof(Settings->Organization),
                         XmlGetChildText(Node, L"Organization"));
    }

    for (Component = UnattendGetComponent(Root, UnattendPassWindowsPE, Architecture, ComponentIntlWinPE, NULL);
         Component;
         Component = UnattendGetComponent(Root, UnattendPassWindowsPE, Architecture, ComponentIntlWinPE, Component))
    {
        UnattendCopyText(Settings->SetupUILanguage, _countof(Settings->SetupUILanguage),
                         XmlGetChildText(XmlGetChild(Component, L"SetupUILanguage"), L"UILanguage"));
        UnattendCopyText(Settings->UILanguage, _countof(Settings->UILanguage),
                         XmlGetChildText(Component, L"UILanguage"));
        UnattendCopyText(Settings->InputLocale, _countof(Settings->InputLocale),
                         XmlGetChildText(Component, L"InputLocale"));
        UnattendCopyText(Settings->SystemLocale, _countof(Settings->SystemLocale),
                         XmlGetChildText(Component, L"SystemLocale"));
        UnattendCopyText(Settings->UserLocale, _countof(Settings->UserLocale),
                         XmlGetChildText(Component, L"UserLocale"));
    }

    return STATUS_SUCCESS;
}

static VOID
UnattendParseCommands(
    _In_opt_ PXML_NODE ListNode,
    _In_ PCWSTR ItemName,
    _In_ PCWSTR CommandName,
    _Inout_ PUNATTEND_COMMAND Commands,
    _Inout_ PULONG Count)
{
    PXML_NODE Node;
    ULONG Index = 0;

    if (!ListNode)
        return;

    /* The list of a later pass replaces that of an earlier one */
    UnattendFreeCommands(Commands, Count);

    for (Node = XmlGetChild(ListNode, ItemName);
         Node;
         Node = XmlGetNextSibling(Node, ItemName), Index++)
    {
        PUNATTEND_COMMAND Command;
        PCWSTR CommandLine;
        ULONG Order;

        if (UnattendIsRemovedItem(Node))
            continue;

        CommandLine = XmlGetChildText(Node, CommandName);
        if (!CommandLine || !*CommandLine)
            continue;
        if (!UnattendParseUlong(XmlGetChildText(Node, L"Order"), &Order))
            Order = Index + 1;

        Command = UNATTEND_INSERT(Commands, *Count, UNATTEND_MAX_COMMANDS, Order);
        if (!Command)
            break;
        Command->CommandLine = UnattendDupString(CommandLine);
    }
}

static VOID
UnattendFreeAccounts(
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings)
{
    ULONG i;

    for (i = 0; i < Settings->AccountCount; i++)
    {
        PUNATTEND_ACCOUNT Account = &Settings->Accounts[i];
        UnattendFree(Account->Name);
        UnattendFreePassword(Account->Password);
        UnattendFree(Account->DisplayName);
        UnattendFree(Account->Description);
        UnattendFree(Account->Group);
    }
    RtlZeroMemory(Settings->Accounts, sizeof(Settings->Accounts));
    Settings->AccountCount = 0;
}

static VOID
UnattendParseShellSetup(
    _In_ PXML_NODE Component,
    _In_ UNATTEND_PASS Pass,
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings)
{
    PXML_NODE Node, Child;
    BOOLEAN Bool;
    ULONG Value;

    /* ComputerName is only valid in the specialize pass */
    if (Pass == UnattendPassSpecialize)
        UnattendSetString(&Settings->ComputerName, XmlGetChildText(Component, L"ComputerName"));

    UnattendSetString(&Settings->TimeZone, XmlGetChildText(Component, L"TimeZone"));
    UnattendSetString(&Settings->RegisteredOwner, XmlGetChildText(Component, L"RegisteredOwner"));
    UnattendSetString(&Settings->RegisteredOrganization, XmlGetChildText(Component, L"RegisteredOrganization"));

    if (UnattendParseBoolean(XmlGetChildText(Component, L"DisableAutoDaylightTimeSet"), &Bool))
    {
        Settings->DisableAutoDaylightTimeSetSpecified = TRUE;
        Settings->DisableAutoDaylightTimeSet = Bool;
    }

    Node = XmlGetChild(Component, L"Display");
    if (Node)
    {
        if (UnattendParseUlong(XmlGetChildText(Node, L"ColorDepth"), &Value))
            Settings->ColorDepth = Value;
        if (UnattendParseUlong(XmlGetChildText(Node, L"HorizontalResolution"), &Value))
            Settings->HorizontalResolution = Value;
        if (UnattendParseUlong(XmlGetChildText(Node, L"VerticalResolution"), &Value))
            Settings->VerticalResolution = Value;
        if (UnattendParseUlong(XmlGetChildText(Node, L"RefreshRate"), &Value))
            Settings->RefreshRate = Value;
    }

    Node = XmlGetChild(Component, L"AutoLogon");
    if (Node)
    {
        Settings->AutoLogonSpecified = TRUE;
        if (!UnattendParseBoolean(XmlGetChildText(Node, L"Enabled"), &Settings->AutoLogonEnabled))
            Settings->AutoLogonEnabled = FALSE;

        UnattendFree(Settings->AutoLogonUsername);
        Settings->AutoLogonUsername = UnattendDupString(XmlGetChildText(Node, L"Username"));
        UnattendFree(Settings->AutoLogonDomain);
        Settings->AutoLogonDomain = UnattendDupString(XmlGetChildText(Node, L"Domain"));

        UnattendFreePassword(Settings->AutoLogonPassword);
        Settings->AutoLogonPassword = NULL;
        Child = XmlGetChild(Node, L"Password");
        if (Child)
            Settings->AutoLogonPassword = UnattendGetPassword(Child, L"Password");

        Settings->LogonCountSpecified =
            UnattendParseUlong(XmlGetChildText(Node, L"LogonCount"), &Settings->LogonCount);
    }

    /* UserAccounts, FirstLogonCommands and LogonCommands are only valid in oobeSystem */
    if (Pass != UnattendPassOobeSystem)
        return;

    Node = XmlGetChild(Component, L"UserAccounts");
    if (Node)
    {
        Child = XmlGetChild(Node, L"AdministratorPassword");
        if (Child)
        {
            UnattendFreePassword(Settings->AdministratorPassword);
            Settings->AdministratorPassword = UnattendGetPassword(Child, L"AdministratorPassword");
        }

        Child = XmlGetChild(Node, L"LocalAccounts");
        if (Child)
        {
            PXML_NODE Account;

            UnattendFreeAccounts(Settings);
            for (Account = XmlGetChild(Child, L"LocalAccount");
                 Account;
                 Account = XmlGetNextSibling(Account, L"LocalAccount"))
            {
                PUNATTEND_ACCOUNT Entry;
                PCWSTR Name = XmlGetChildText(Account, L"Name");
                PXML_NODE Password;

                if (UnattendIsRemovedItem(Account) || !Name || !*Name)
                    continue;
                if (Settings->AccountCount >= UNATTEND_MAX_ACCOUNTS)
                    break;

                Entry = &Settings->Accounts[Settings->AccountCount++];
                Entry->Name = UnattendDupString(Name);
                Entry->DisplayName = UnattendDupString(XmlGetChildText(Account, L"DisplayName"));
                Entry->Description = UnattendDupString(XmlGetChildText(Account, L"Description"));
                Entry->Group = UnattendDupString(XmlGetChildText(Account, L"Group"));
                Password = XmlGetChild(Account, L"Password");
                if (Password)
                    Entry->Password = UnattendGetPassword(Password, L"Password");
            }
        }
    }

    UnattendParseCommands(XmlGetChild(Component, L"FirstLogonCommands"),
                          L"SynchronousCommand", L"CommandLine",
                          Settings->FirstLogonCommands, &Settings->FirstLogonCommandCount);
    UnattendParseCommands(XmlGetChild(Component, L"LogonCommands"),
                          L"AsynchronousCommand", L"CommandLine",
                          Settings->LogonCommands, &Settings->LogonCommandCount);
}

NTSTATUS
UnattendMergeSetupSettings(
    _In_ PXML_NODE Root,
    _In_ PCWSTR Architecture,
    _In_ UNATTEND_PASS Pass,
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings)
{
    PXML_NODE Component;

    if (!UnattendHasPass(Root, Pass, Architecture))
        return STATUS_NOT_FOUND;

    switch (Pass)
    {
        case UnattendPassWindowsPE:
        {
            /* The user data entered during windowsPE becomes the registered owner */
            for (Component = UnattendGetComponent(Root, Pass, Architecture, ComponentSetup, NULL);
                 Component;
                 Component = UnattendGetComponent(Root, Pass, Architecture, ComponentSetup, Component))
            {
                PXML_NODE UserData = XmlGetChild(Component, L"UserData");
                UnattendSetString(&Settings->RegisteredOwner, XmlGetChildText(UserData, L"FullName"));
                UnattendSetString(&Settings->RegisteredOrganization, XmlGetChildText(UserData, L"Organization"));
            }
            break;
        }

        case UnattendPassSpecialize:
        case UnattendPassOobeSystem:
        {
            for (Component = UnattendGetComponent(Root, Pass, Architecture, ComponentShellSetup, NULL);
                 Component;
                 Component = UnattendGetComponent(Root, Pass, Architecture, ComponentShellSetup, Component))
            {
                UnattendParseShellSetup(Component, Pass, Settings);
            }

            /* RunSynchronous is only valid in specialize (and auditUser) */
            if (Pass != UnattendPassSpecialize)
                break;

            for (Component = UnattendGetComponent(Root, Pass, Architecture, ComponentDeployment, NULL);
                 Component;
                 Component = UnattendGetComponent(Root, Pass, Architecture, ComponentDeployment, Component))
            {
                UnattendParseCommands(XmlGetChild(Component, L"RunSynchronous"),
                                      L"RunSynchronousCommand", L"Path",
                                      Settings->RunSynchronous, &Settings->RunSynchronousCount);
            }
            break;
        }

        default:
            break;
    }

    return STATUS_SUCCESS;
}

VOID
UnattendFreeSetupSettings(
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings)
{
    UnattendFree(Settings->ComputerName);
    UnattendFree(Settings->TimeZone);
    UnattendFree(Settings->RegisteredOwner);
    UnattendFree(Settings->RegisteredOrganization);
    UnattendFreePassword(Settings->AdministratorPassword);
    UnattendFreeAccounts(Settings);
    UnattendFree(Settings->AutoLogonUsername);
    UnattendFree(Settings->AutoLogonDomain);
    UnattendFreePassword(Settings->AutoLogonPassword);
    UnattendFreeCommands(Settings->FirstLogonCommands, &Settings->FirstLogonCommandCount);
    UnattendFreeCommands(Settings->LogonCommands, &Settings->LogonCommandCount);
    UnattendFreeCommands(Settings->RunSynchronous, &Settings->RunSynchronousCount);
    RtlZeroMemory(Settings, sizeof(*Settings));
}

NTSTATUS
UnattendLoadAnswerFile(
    _In_ PCWSTR NtPath,
    _Out_ PXML_NODE* Root)
{
    NTSTATUS Status;
    UNICODE_STRING FileName;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    FILE_STANDARD_INFORMATION FileInfo;
    HANDLE FileHandle;
    PVOID Buffer;
    ULONG Size;

    *Root = NULL;

    RtlInitUnicodeString(&FileName, NtPath);
    InitializeObjectAttributes(&ObjectAttributes, &FileName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenFile(&FileHandle,
                        FILE_GENERIC_READ,
                        &ObjectAttributes,
                        &IoStatusBlock,
                        FILE_SHARE_READ | FILE_SHARE_WRITE,
                        FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtQueryInformationFile(FileHandle, &IoStatusBlock, &FileInfo,
                                    sizeof(FileInfo), FileStandardInformation);
    if (!NT_SUCCESS(Status))
        goto Quit;
    if (FileInfo.EndOfFile.QuadPart > UNATTEND_MAX_FILE_SIZE)
    {
        Status = STATUS_FILE_TOO_LARGE;
        goto Quit;
    }
    Size = FileInfo.EndOfFile.LowPart;

    Buffer = UnattendAlloc(Size + 1);
    if (!Buffer)
    {
        Status = STATUS_NO_MEMORY;
        goto Quit;
    }

    Status = NtReadFile(FileHandle, NULL, NULL, NULL, &IoStatusBlock,
                        Buffer, Size, NULL, NULL);
    if (NT_SUCCESS(Status))
    {
        Status = XmlParseDocument(Buffer, IoStatusBlock.Information, Root);
        if (NT_SUCCESS(Status) && wcscmp((*Root)->LocalName, L"unattend") != 0)
        {
            DPRINT1("'%S' is not an answer file\n", NtPath);
            XmlFreeDocument(*Root);
            *Root = NULL;
            Status = STATUS_INVALID_PARAMETER;
        }
    }
    UnattendFree(Buffer);

Quit:
    NtClose(FileHandle);
    return Status;
}

static BOOLEAN
UnattendTryAnswerFile(
    _In_ PCWSTR Directory,
    _In_ PCWSTR FileName,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _Out_writes_z_(cchPath) PWSTR Path,
    _In_ SIZE_T cchPath)
{
    WCHAR Candidate[MAX_PATH];
    PXML_NODE Root;
    BOOLEAN Found;
    SIZE_T Length;

    if (!Directory || !*Directory)
        return FALSE;

    RtlStringCchCopyW(Candidate, _countof(Candidate), Directory);
    Length = wcslen(Candidate);
    if (*FileName && Length && Candidate[Length - 1] != L'\\' && *FileName != L'\\')
        RtlStringCchCatW(Candidate, _countof(Candidate), L"\\");
    if (!NT_SUCCESS(RtlStringCchCatW(Candidate, _countof(Candidate), FileName)))
        return FALSE;

    if (!NT_SUCCESS(UnattendLoadAnswerFile(Candidate, &Root)))
        return FALSE;

    /* An answer file is only used if it has settings for the current pass */
    Found = UnattendHasPass(Root, Pass, Architecture);
    XmlFreeDocument(Root);
    if (!Found)
    {
        DPRINT1("Answer file '%S' has no %S settings, ignored\n",
                Candidate, UnattendGetPassName(Pass));
        return FALSE;
    }

    DPRINT1("Using answer file '%S' for the %S pass\n", Candidate, UnattendGetPassName(Pass));
    return NT_SUCCESS(RtlStringCchCopyW(Path, cchPath, Candidate));
}

static BOOLEAN
UnattendTryRegistryAnswerFile(
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _Out_writes_z_(cchPath) PWSTR Path,
    _In_ SIZE_T cchPath)
{
    UNICODE_STRING KeyName = RTL_CONSTANT_STRING(L"\\Registry\\Machine\\SYSTEM\\Setup");
    UNICODE_STRING ValueName = RTL_CONSTANT_STRING(L"UnattendFile");
    UNICODE_STRING DosPath, NtPath;
    OBJECT_ATTRIBUTES ObjectAttributes;
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + MAX_PATH * sizeof(WCHAR)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    WCHAR FileName[MAX_PATH];
    HANDLE KeyHandle;
    ULONG Length;
    NTSTATUS Status;
    BOOLEAN Found;

    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
        return FALSE;
    Status = NtQueryValueKey(KeyHandle, &ValueName, KeyValuePartialInformation,
                             Buffer, sizeof(Buffer) - sizeof(WCHAR), &Length);
    NtClose(KeyHandle);
    if (!NT_SUCCESS(Status) || (Info->Type != REG_SZ && Info->Type != REG_EXPAND_SZ) ||
        Info->DataLength < sizeof(WCHAR))
    {
        return FALSE;
    }

    RtlZeroMemory(FileName, sizeof(FileName));
    RtlCopyMemory(FileName, Info->Data, min(Info->DataLength, sizeof(FileName) - sizeof(WCHAR)));
    RtlInitUnicodeString(&DosPath, FileName);
    if (!RtlDosPathNameToNtPathName_U(DosPath.Buffer, &NtPath, NULL, NULL))
        return FALSE;

    /* The answer file pointed to by the registry may have any name */
    Found = UnattendTryAnswerFile(NtPath.Buffer, L"", Pass, Architecture, Path, cchPath);
    RtlFreeUnicodeString(&NtPath);
    return Found;
}

static BOOLEAN
UnattendTryDrives(
    _In_ UCHAR DriveType,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _Out_writes_z_(cchPath) PWSTR Path,
    _In_ SIZE_T cchPath)
{
    PROCESS_DEVICEMAP_INFORMATION DeviceMap;
    NTSTATUS Status;
    ULONG Drive;

    Status = NtQueryInformationProcess(NtCurrentProcess(),
                                       ProcessDeviceMap,
                                       &DeviceMap.Query,
                                       sizeof(DeviceMap.Query),
                                       NULL);
    if (!NT_SUCCESS(Status))
        return FALSE;

    /* In order of drive letter, at the root of the drive */
    for (Drive = 0; Drive < 26; Drive++)
    {
        WCHAR Root[] = L"\\??\\A:\\";

        if (!(DeviceMap.Query.DriveMap & (1 << Drive)) ||
            DeviceMap.Query.DriveType[Drive] != DriveType)
        {
            continue;
        }

        Root[4] = (WCHAR)(L'A' + Drive);
        if (UnattendTryAnswerFile(Root, L"Autounattend.xml", Pass, Architecture, Path, cchPath))
            return TRUE;
    }
    return FALSE;
}

BOOLEAN
UnattendFindAnswerFile(
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _In_ PUNATTEND_SEARCH_PATHS Paths,
    _Out_writes_z_(cchPath) PWSTR Path,
    _In_ SIZE_T cchPath)
{
    WCHAR Directory[MAX_PATH];
    BOOLEAN PreInstallPass = (Pass == UnattendPassWindowsPE || Pass == UnattendPassOfflineServicing);

    *Path = UNICODE_NULL;

    /* 1. HKLM\System\Setup!UnattendFile */
    if (UnattendTryRegistryAnswerFile(Pass, Architecture, Path, cchPath))
        return TRUE;

    /* 2. %WINDIR%\Panther\Unattend is only searched on downlevel installations.
     * 3. %WINDIR%\Panther, where Setup caches the answer file between passes */
    if (Paths->WindowsDirectory &&
        NT_SUCCESS(RtlStringCchPrintfW(Directory, _countof(Directory), L"%s\\Panther",
                                       Paths->WindowsDirectory)) &&
        (UnattendTryAnswerFile(Directory, L"unattend.xml", Pass, Architecture, Path, cchPath) ||
         UnattendTryAnswerFile(Directory, L"autounattend.xml", Pass, Architecture, Path, cchPath)))
    {
        return TRUE;
    }

    /* 4. Removable read/write media, 5. removable read-only media */
    if (UnattendTryDrives(DRIVE_REMOVABLE, Pass, Architecture, Path, cchPath) ||
        UnattendTryDrives(DRIVE_CDROM, Pass, Architecture, Path, cchPath))
    {
        return TRUE;
    }

    /* 6. \Sources of the distribution for windowsPE and offlineServicing,
     *    %WINDIR%\System32\Sysprep for all the other passes */
    if (PreInstallPass)
    {
        if (Paths->SetupSourceRoot &&
            NT_SUCCESS(RtlStringCchPrintfW(Directory, _countof(Directory), L"%s\\Sources",
                                           Paths->SetupSourceRoot)) &&
            UnattendTryAnswerFile(Directory, L"Autounattend.xml", Pass, Architecture, Path, cchPath))
        {
            return TRUE;
        }
    }
    else
    {
        if (Paths->WindowsDirectory &&
            NT_SUCCESS(RtlStringCchPrintfW(Directory, _countof(Directory), L"%s\\System32\\Sysprep",
                                           Paths->WindowsDirectory)) &&
            UnattendTryAnswerFile(Directory, L"unattend.xml", Pass, Architecture, Path, cchPath))
        {
            return TRUE;
        }
    }

    /* 7. %SYSTEMDRIVE% */
    if (UnattendTryAnswerFile(Paths->SystemDrive, L"unattend.xml", Pass, Architecture, Path, cchPath) ||
        UnattendTryAnswerFile(Paths->SystemDrive, L"autounattend.xml", Pass, Architecture, Path, cchPath))
    {
        return TRUE;
    }

    /* 8. Root of the drive Setup is running from */
    if (UnattendTryAnswerFile(Paths->SetupSourceRoot, L"unattend.xml", Pass, Architecture, Path, cchPath) ||
        UnattendTryAnswerFile(Paths->SetupSourceRoot, L"autounattend.xml", Pass, Architecture, Path, cchPath))
    {
        return TRUE;
    }

    return FALSE;
}

NTSTATUS
UnattendTimeZoneNameToIndex(
    _In_ PCWSTR TimeZoneName,
    _Out_ PULONG Index,
    _Out_opt_ PBOOLEAN DaylightSavingOff)
{
    static const WCHAR DstOffSuffix[] = L"_dstoff";
    WCHAR KeyPath[MAX_PATH];
    WCHAR Name[128];
    UNICODE_STRING KeyName, ValueName = RTL_CONSTANT_STRING(L"Index");
    OBJECT_ATTRIBUTES ObjectAttributes;
    UCHAR Buffer[FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION Info = (PKEY_VALUE_PARTIAL_INFORMATION)Buffer;
    HANDLE KeyHandle;
    SIZE_T Length;
    ULONG ResultLength;
    NTSTATUS Status;
    BOOLEAN DstOff = FALSE;

    *Index = 0;
    if (DaylightSavingOff)
        *DaylightSavingOff = FALSE;

    Status = RtlStringCchCopyW(Name, _countof(Name), TimeZoneName);
    if (!NT_SUCCESS(Status))
        return STATUS_INVALID_PARAMETER;

    /* "<name>_dstoff" selects the time zone without daylight saving time */
    Length = wcslen(Name);
    if (Length >= _countof(DstOffSuffix) - 1 &&
        _wcsicmp(&Name[Length - (_countof(DstOffSuffix) - 1)], DstOffSuffix) == 0)
    {
        Length -= _countof(DstOffSuffix) - 1;
        Name[Length] = UNICODE_NULL;
        DstOff = TRUE;
    }

    /* The name is a registry key name */
    if (Length == 0 || wcschr(Name, L'\\'))
        return STATUS_INVALID_PARAMETER;

    Status = RtlStringCchPrintfW(KeyPath, _countof(KeyPath),
                                 L"\\Registry\\Machine\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\%s",
                                 Name);
    if (!NT_SUCCESS(Status))
        return STATUS_INVALID_PARAMETER;

    RtlInitUnicodeString(&KeyName, KeyPath);
    InitializeObjectAttributes(&ObjectAttributes, &KeyName, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Status = NtOpenKey(&KeyHandle, KEY_QUERY_VALUE, &ObjectAttributes);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtQueryValueKey(KeyHandle, &ValueName, KeyValuePartialInformation,
                             Buffer, sizeof(Buffer), &ResultLength);
    NtClose(KeyHandle);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Info->Type != REG_DWORD || Info->DataLength != sizeof(ULONG))
        return STATUS_OBJECT_TYPE_MISMATCH;

    *Index = *(PULONG)Info->Data;
    if (DaylightSavingOff)
        *DaylightSavingOff = DstOff;
    return STATUS_SUCCESS;
}

static BOOLEAN
UnattendParseHex(
    _In_reads_(Length) PCWSTR Text,
    _In_ SIZE_T Length,
    _Out_ PULONG Value)
{
    ULONG Result = 0;
    SIZE_T i;

    *Value = 0;
    if (Length == 0 || Length > 8)
        return FALSE;

    for (i = 0; i < Length; i++)
    {
        WCHAR c = Text[i];

        if (c >= L'0' && c <= L'9')
            Result = (Result << 4) | (c - L'0');
        else if (c >= L'a' && c <= L'f')
            Result = (Result << 4) | (c - L'a' + 10);
        else if (c >= L'A' && c <= L'F')
            Result = (Result << 4) | (c - L'A' + 10);
        else
            return FALSE;
    }

    *Value = Result;
    return TRUE;
}

NTSTATUS
UnattendLocaleToLcid(
    _In_ PCWSTR Locale,
    _Out_ PULONG Lcid)
{
    typedef NTSTATUS (NTAPI *PRTL_LOCALE_NAME_TO_LCID)(PCWSTR, PULONG, ULONG);
    static PRTL_LOCALE_NAME_TO_LCID pRtlLocaleNameToLcid = NULL;
    static BOOLEAN Looked = FALSE;

    *Lcid = 0;
    if (!Locale || !*Locale)
        return STATUS_INVALID_PARAMETER;

    if (UnattendParseHex(Locale, wcslen(Locale), Lcid))
        return (*Lcid ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER);

    /* Locale names are resolved by NTDLL; RtlLocaleNameToLcid is only
     * exported by NT6+ builds of it, so look it up at run time. */
    if (!Looked)
    {
        UNICODE_STRING NtdllName = RTL_CONSTANT_STRING(L"ntdll.dll");
        ANSI_STRING ProcName = RTL_CONSTANT_STRING("RtlLocaleNameToLcid");
        PVOID Ntdll;

        if (NT_SUCCESS(LdrGetDllHandle(NULL, NULL, &NtdllName, &Ntdll)))
            LdrGetProcedureAddress(Ntdll, &ProcName, 0, (PVOID*)&pRtlLocaleNameToLcid);
        Looked = TRUE;
    }
    if (!pRtlLocaleNameToLcid)
    {
        DPRINT1("Cannot resolve locale name '%S' on this system\n", Locale);
        return STATUS_NOT_SUPPORTED;
    }

    return pRtlLocaleNameToLcid(Locale, Lcid, 0);
}

NTSTATUS
UnattendInputLocaleToLayout(
    _In_ PCWSTR InputLocale,
    _Out_ PULONG Klid)
{
    WCHAR First[UNATTEND_LOCALE_NAME_MAX];
    PCWSTR End, Colon;
    SIZE_T Length;
    ULONG Lcid;
    NTSTATUS Status;

    *Klid = 0;
    if (!InputLocale)
        return STATUS_INVALID_PARAMETER;

    /* The first input locale is the default one */
    End = wcschr(InputLocale, L';');
    Length = End ? (SIZE_T)(End - InputLocale) : wcslen(InputLocale);
    if (Length == 0 || Length >= _countof(First))
        return STATUS_INVALID_PARAMETER;
    RtlCopyMemory(First, InputLocale, Length * sizeof(WCHAR));
    First[Length] = UNICODE_NULL;

    /* "0409:00000409": language identifier and keyboard layout */
    Colon = wcschr(First, L':');
    if (Colon)
    {
        PCWSTR Layout = Colon + 1;
        Length = wcslen(Layout);

        /* Keyboard layout with an input method, "{CLSID}{GUID}", is unsupported */
        if (!UnattendParseHex(Layout, Length, Klid) || *Klid == 0)
            return STATUS_NOT_SUPPORTED;
        return STATUS_SUCCESS;
    }

    /* A locale name selects the default keyboard layout of that locale,
     * whose KLID is the LANGID of the locale */
    Status = UnattendLocaleToLcid(First, &Lcid);
    if (!NT_SUCCESS(Status))
        return Status;
    *Klid = LANGIDFROMLCID(Lcid);
    return STATUS_SUCCESS;
}

/* EOF */
