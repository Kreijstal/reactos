/*
 * PROJECT:     ReactOS Setup Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Windows (Vista+) answer file (unattend.xml) support
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

#pragma once

#include "xmlparse.h"

/*
 * Implements the subset of the "Unattended Windows Setup Reference" that
 * ReactOS has equivalents for. This module only depends on NTDLL, so that
 * both the native text-mode setup (windowsPE pass) and the Win32 GUI setup
 * (specialize and oobeSystem passes) can use it.
 *
 * Settings ReactOS has no equivalent for, unknown elements and unknown
 * components are ignored, like Windows Setup ignores unknown components.
 */

typedef enum _UNATTEND_PASS
{
    UnattendPassWindowsPE = 0,
    UnattendPassOfflineServicing,
    UnattendPassGeneralize,
    UnattendPassSpecialize,
    UnattendPassAuditSystem,
    UnattendPassAuditUser,
    UnattendPassOobeSystem,
    UnattendPassMax
} UNATTEND_PASS;

#define UNATTEND_MAX_DISKS          8
#define UNATTEND_MAX_PARTITIONS     16
#define UNATTEND_MAX_ACCOUNTS       16
#define UNATTEND_MAX_COMMANDS       64

/* LOCALE_NAME_MAX_LENGTH */
#define UNATTEND_LOCALE_NAME_MAX    85

typedef enum _UNATTEND_PARTITION_TYPE
{
    UnattendPartitionPrimary = 0,
    UnattendPartitionExtended,
    UnattendPartitionLogical,
    UnattendPartitionEFI,
    UnattendPartitionMSR
} UNATTEND_PARTITION_TYPE;

typedef struct _UNATTEND_CREATE_PARTITION
{
    ULONG Order;
    UNATTEND_PARTITION_TYPE Type;
    ULONG SizeMB;       ///< Size in MB (2^20 bytes); ignored if Extend is set
    BOOLEAN Extend;     ///< Use all the remaining space
} UNATTEND_CREATE_PARTITION, *PUNATTEND_CREATE_PARTITION;

typedef struct _UNATTEND_MODIFY_PARTITION
{
    ULONG Order;
    ULONG PartitionID;  ///< 1-based, in on-disk order, extended containers excluded
    BOOLEAN ActiveSpecified;
    BOOLEAN Active;
    BOOLEAN Extend;
    WCHAR Format[8];    ///< "NTFS", "FAT32" or empty if not formatted
    WCHAR Label[33];
    WCHAR Letter;       ///< Drive letter or UNICODE_NULL
} UNATTEND_MODIFY_PARTITION, *PUNATTEND_MODIFY_PARTITION;

typedef struct _UNATTEND_DISK
{
    ULONG DiskID;       ///< 0-based disk number
    BOOLEAN WillWipeDisk;
    ULONG CreateCount;
    UNATTEND_CREATE_PARTITION Create[UNATTEND_MAX_PARTITIONS]; ///< Sorted by Order
    ULONG ModifyCount;
    UNATTEND_MODIFY_PARTITION Modify[UNATTEND_MAX_PARTITIONS]; ///< Sorted by Order
} UNATTEND_DISK, *PUNATTEND_DISK;

/* Settings of the windowsPE configuration pass */
typedef struct _UNATTEND_WINPE_SETTINGS
{
    /* Microsoft-Windows-Setup */
    ULONG DiskCount;
    UNATTEND_DISK Disks[UNATTEND_MAX_DISKS];
    BOOLEAN InstallToSpecified;
    ULONG InstallToDiskID;
    ULONG InstallToPartitionID;
    BOOLEAN InstallToAvailablePartition;
    WCHAR FullName[256];
    WCHAR Organization[256];

    /* Microsoft-Windows-International-Core-WinPE */
    WCHAR SetupUILanguage[UNATTEND_LOCALE_NAME_MAX];
    WCHAR UILanguage[UNATTEND_LOCALE_NAME_MAX];
    WCHAR InputLocale[256];
    WCHAR SystemLocale[UNATTEND_LOCALE_NAME_MAX];
    WCHAR UserLocale[UNATTEND_LOCALE_NAME_MAX];
} UNATTEND_WINPE_SETTINGS, *PUNATTEND_WINPE_SETTINGS;

typedef struct _UNATTEND_COMMAND
{
    ULONG Order;
    PWSTR CommandLine;
} UNATTEND_COMMAND, *PUNATTEND_COMMAND;

typedef struct _UNATTEND_ACCOUNT
{
    PWSTR Name;
    PWSTR Password;     ///< Decoded; NULL if none
    PWSTR DisplayName;
    PWSTR Description;
    PWSTR Group;        ///< Semicolon-separated list of local groups
} UNATTEND_ACCOUNT, *PUNATTEND_ACCOUNT;

/* Settings of the specialize and oobeSystem configuration passes */
typedef struct _UNATTEND_SETUP_SETTINGS
{
    /* Microsoft-Windows-Shell-Setup */
    PWSTR ComputerName;
    PWSTR TimeZone;     ///< Windows time zone (key) name
    BOOLEAN DisableAutoDaylightTimeSetSpecified;
    BOOLEAN DisableAutoDaylightTimeSet;
    PWSTR RegisteredOwner;
    PWSTR RegisteredOrganization;
    PWSTR AdministratorPassword;    ///< Decoded; NULL if not specified

    ULONG AccountCount;
    UNATTEND_ACCOUNT Accounts[UNATTEND_MAX_ACCOUNTS];

    BOOLEAN AutoLogonSpecified;
    BOOLEAN AutoLogonEnabled;
    PWSTR AutoLogonUsername;
    PWSTR AutoLogonDomain;
    PWSTR AutoLogonPassword;        ///< Decoded
    BOOLEAN LogonCountSpecified;
    ULONG LogonCount;

    ULONG FirstLogonCommandCount;
    UNATTEND_COMMAND FirstLogonCommands[UNATTEND_MAX_COMMANDS]; ///< Sorted by Order
    ULONG LogonCommandCount;
    UNATTEND_COMMAND LogonCommands[UNATTEND_MAX_COMMANDS];      ///< Sorted by Order; asynchronous

    ULONG ColorDepth;               ///< 0 if not specified
    ULONG HorizontalResolution;
    ULONG VerticalResolution;
    ULONG RefreshRate;

    /* Microsoft-Windows-Deployment */
    ULONG RunSynchronousCount;
    UNATTEND_COMMAND RunSynchronous[UNATTEND_MAX_COMMANDS];     ///< Sorted by Order
} UNATTEND_SETUP_SETTINGS, *PUNATTEND_SETUP_SETTINGS;

/* Paths used for the implicit answer file search. All are NT paths. */
typedef struct _UNATTEND_SEARCH_PATHS
{
    PCWSTR WindowsDirectory;    ///< %WINDIR%, e.g. "\SystemRoot"
    PCWSTR SystemDrive;         ///< Root of %SYSTEMDRIVE%, or NULL
    PCWSTR SetupSourceRoot;     ///< Root of the installation media, or NULL
} UNATTEND_SEARCH_PATHS, *PUNATTEND_SEARCH_PATHS;


PCWSTR
UnattendGetPassName(
    _In_ UNATTEND_PASS Pass);

/* Architecture name used in processorArchitecture: "x86", "amd64", "arm64"... */
PCWSTR
UnattendGetNativeArchitecture(VOID);

/* Returns the next component named ComponentName (any if NULL) of the given
 * configuration pass, that applies to the given architecture */
PXML_NODE
UnattendGetComponent(
    _In_ PXML_NODE Root,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _In_opt_ PCWSTR ComponentName,
    _In_opt_ PXML_NODE Previous);

BOOLEAN
UnattendHasPass(
    _In_ PXML_NODE Root,
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture);

BOOLEAN
UnattendParseBoolean(
    _In_opt_ PCWSTR Text,
    _Out_ PBOOLEAN Value);

BOOLEAN
UnattendParseUlong(
    _In_opt_ PCWSTR Text,
    _Out_ PULONG Value);

/**
 * @brief
 * Decode a password that "Hide sensitive data" stored in an answer file:
 * the Base64 encoding of the UTF-16LE string Password + Suffix, where the
 * suffix is the name of the element ("Password" for local accounts and
 * AutoLogon, "AdministratorPassword" for the administrator password).
 **/
BOOLEAN
UnattendDecodeHiddenPassword(
    _In_ PCWSTR Encoded,
    _In_ PCWSTR Suffix,
    _Out_writes_z_(cchPassword) PWSTR Password,
    _In_ SIZE_T cchPassword);

/* Decode a <Password> (or <AdministratorPassword>) element with its
 * <Value> and <PlainText> children. The result is allocated. */
PWSTR
UnattendGetPassword(
    _In_ PXML_NODE PasswordNode,
    _In_ PCWSTR Suffix);

NTSTATUS
UnattendGetWindowsPESettings(
    _In_ PXML_NODE Root,
    _In_ PCWSTR Architecture,
    _Out_ PUNATTEND_WINPE_SETTINGS Settings);

/* Merge the settings of one pass (windowsPE, specialize or oobeSystem) into
 * Settings. Passes must be merged in the order they run, so that a setting
 * specified by a later pass overrides that of an earlier pass. */
NTSTATUS
UnattendMergeSetupSettings(
    _In_ PXML_NODE Root,
    _In_ PCWSTR Architecture,
    _In_ UNATTEND_PASS Pass,
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings);

VOID
UnattendFreeSetupSettings(
    _Inout_ PUNATTEND_SETUP_SETTINGS Settings);

/* Load and parse an answer file. Fails if it is not an <unattend> document. */
NTSTATUS
UnattendLoadAnswerFile(
    _In_ PCWSTR NtPath,
    _Out_ PXML_NODE* Root);

/**
 * @brief
 * Implicit answer file search, in the documented order. The first answer
 * file that is well-formed and has settings for the given pass and
 * architecture is returned, as an NT path.
 **/
BOOLEAN
UnattendFindAnswerFile(
    _In_ UNATTEND_PASS Pass,
    _In_ PCWSTR Architecture,
    _In_ PUNATTEND_SEARCH_PATHS Paths,
    _Out_writes_z_(cchPath) PWSTR Path,
    _In_ SIZE_T cchPath);

/**
 * @brief
 * Map a Windows time zone name (as used by Microsoft-Windows-Shell-Setup
 * TimeZone, e.g. "W. Europe Standard Time") to the index of the time zone
 * in the registry. The "_dstoff" suffix disables daylight saving time.
 **/
NTSTATUS
UnattendTimeZoneNameToIndex(
    _In_ PCWSTR TimeZoneName,
    _Out_ PULONG Index,
    _Out_opt_ PBOOLEAN DaylightSavingOff);

/**
 * @brief
 * Map a locale as written in an answer file to an LCID. Accepts a locale
 * name ("en-US") or a hexadecimal LCID ("0409", "00000409").
 **/
NTSTATUS
UnattendLocaleToLcid(
    _In_ PCWSTR Locale,
    _Out_ PULONG Lcid);

/**
 * @brief
 * Map the first input locale of an InputLocale setting to a keyboard
 * layout identifier (KLID). InputLocale is a semicolon-separated list of
 * "<LANGID>:<KLID>" pairs or locale names, the first one being the default.
 **/
NTSTATUS
UnattendInputLocaleToLayout(
    _In_ PCWSTR InputLocale,
    _Out_ PULONG Klid);

/* EOF */
