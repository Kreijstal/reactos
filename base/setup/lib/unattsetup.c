/*
 * PROJECT:     ReactOS Setup Library
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Answer file (unattend.xml) support for the windowsPE pass
 * COPYRIGHT:   Copyright 2026 Kreijstal <rainb@tfwno.gf>
 */

/* INCLUDES *****************************************************************/

#include "precomp.h"
#include "filesup.h"
#include "partlist.h"
#include "fsutil.h"
#include "mui.h"

#include "setuplib.h"
#include "unattxml.h"

#define NDEBUG
#include <debug.h>

/* FUNCTIONS ****************************************************************/

/*
 * Windows numbers the partitions of a disk (PartitionID) in on-disk order,
 * starting at 1. Extended partitions don't get a number, but the logical
 * partitions they contain do, at the position of their container.
 */
PPARTENTRY
NTAPI
UnattendGetPartitionByID(
    _In_ PDISKENTRY DiskEntry,
    _In_ ULONG PartitionID)
{
    PLIST_ENTRY Entry, LogicalEntry;
    PPARTENTRY PartEntry;
    ULONG Id = 0;

    for (Entry = DiskEntry->PrimaryPartListHead.Flink;
         Entry != &DiskEntry->PrimaryPartListHead;
         Entry = Entry->Flink)
    {
        PartEntry = CONTAINING_RECORD(Entry, PARTENTRY, ListEntry);
        if (!PartEntry->IsPartitioned)
            continue;

        if (IsContainerPartition(PartEntry->PartitionType))
        {
            for (LogicalEntry = DiskEntry->LogicalPartListHead.Flink;
                 LogicalEntry != &DiskEntry->LogicalPartListHead;
                 LogicalEntry = LogicalEntry->Flink)
            {
                PPARTENTRY LogicalPart = CONTAINING_RECORD(LogicalEntry, PARTENTRY, ListEntry);
                if (LogicalPart->IsPartitioned && ++Id == PartitionID)
                    return LogicalPart;
            }
            continue;
        }

        if (++Id == PartitionID)
            return PartEntry;
    }

    return NULL;
}

ULONG
NTAPI
UnattendGetPartitionID(
    _In_ PPARTENTRY PartEntry)
{
    ULONG Id;
    PPARTENTRY Current;

    if (!PartEntry->IsPartitioned || IsContainerPartition(PartEntry->PartitionType))
        return 0;

    for (Id = 1; (Current = UnattendGetPartitionByID(PartEntry->DiskEntry, Id)) != NULL; Id++)
    {
        if (Current == PartEntry)
            return Id;
    }
    return 0;
}

static PUNATTEND_DISK
UnattendXmlGetDisk(
    _In_ PUNATTEND_WINPE_SETTINGS Settings,
    _In_ ULONG DiskNumber)
{
    ULONG i;

    for (i = 0; i < Settings->DiskCount; i++)
    {
        if (Settings->Disks[i].DiskID == DiskNumber)
            return &Settings->Disks[i];
    }
    return NULL;
}

static VOID
UnattendWipeDisk(
    _In_ PPARTLIST List,
    _In_ PDISKENTRY DiskEntry)
{
    PLIST_ENTRY Entry;
    PPARTENTRY PartEntry;

    for (;;)
    {
        /* Deleting an extended partition deletes the logical ones too */
        for (Entry = DiskEntry->PrimaryPartListHead.Flink;
             Entry != &DiskEntry->PrimaryPartListHead;
             Entry = Entry->Flink)
        {
            PartEntry = CONTAINING_RECORD(Entry, PARTENTRY, ListEntry);
            if (PartEntry->IsPartitioned)
                break;
        }
        if (Entry == &DiskEntry->PrimaryPartListHead)
            break;

        if (!DeletePartition(List, PartEntry, NULL))
        {
            DPRINT1("Failed to delete a partition of disk %lu\n", DiskEntry->DiskNumber);
            break;
        }
    }
}

static BOOLEAN
UnattendCreatePartition(
    _In_ PPARTLIST List,
    _In_ PDISKENTRY DiskEntry,
    _In_ PUNATTEND_CREATE_PARTITION Create)
{
    PLIST_ENTRY Head, Entry;
    PPARTENTRY PartEntry;
    ULONGLONG SizeBytes = 0;
    ULONG_PTR PartitionInfo = 0;
    ERROR_NUMBER Error;

    switch (Create->Type)
    {
        case UnattendPartitionExtended:
            if (DiskEntry->DiskStyle == PARTITION_STYLE_GPT)
            {
                DPRINT1("Extended partitions don't exist on GPT disks\n");
                return FALSE;
            }
            PartitionInfo = PARTITION_EXTENDED;
            break;

        case UnattendPartitionEFI:
            /* An EFI system partition on an MBR disk has type 0xEF */
            if (DiskEntry->DiskStyle != PARTITION_STYLE_GPT)
                PartitionInfo = PARTITION_SYSTEM;
            break;

        case UnattendPartitionMSR:
            /* The Microsoft reserved partition has no use for ReactOS */
            DPRINT1("MSR partition not created on disk %lu\n", DiskEntry->DiskNumber);
            return TRUE;

        default:
            break;
    }

    if (!Create->Extend)
    {
        if (Create->SizeMB == 0)
        {
            DPRINT1("CreatePartition %lu needs either Size or Extend\n", Create->Order);
            return FALSE;
        }
        SizeBytes = (ULONGLONG)Create->SizeMB * 1024 * 1024;
    }

    if (Create->Type == UnattendPartitionLogical)
    {
        if (!DiskEntry->ExtendedPartition)
        {
            DPRINT1("Logical partition requested without an extended partition\n");
            return FALSE;
        }
        Head = &DiskEntry->LogicalPartListHead;
    }
    else
    {
        Head = &DiskEntry->PrimaryPartListHead;
    }

    /* Partitions are created one after the other, in the first free space */
    for (Entry = Head->Flink; Entry != Head; Entry = Entry->Flink)
    {
        PartEntry = CONTAINING_RECORD(Entry, PARTENTRY, ListEntry);
        if (PartEntry->IsPartitioned || PartEntry->SectorCount.QuadPart == 0)
            continue;
        if (SizeBytes && GetPartEntrySizeInBytes(PartEntry) < SizeBytes)
            continue;
        break;
    }
    if (Entry == Head)
    {
        DPRINT1("No room for CreatePartition %lu on disk %lu\n",
                Create->Order, DiskEntry->DiskNumber);
        return FALSE;
    }

    Error = PartitionCreateChecks(PartEntry, SizeBytes, PartitionInfo);
    if (Error != NOT_AN_ERROR)
    {
        DPRINT1("CreatePartition %lu rejected, error %lu\n", Create->Order, Error);
        return FALSE;
    }

    if (!CreatePartition(List, PartEntry, SizeBytes, PartitionInfo))
    {
        DPRINT1("CreatePartition %lu failed\n", Create->Order);
        return FALSE;
    }
    return TRUE;
}

static BOOLEAN
UnattendApplyDiskConfiguration(
    _In_ PPARTLIST List,
    _In_ PUNATTEND_WINPE_SETTINGS Settings)
{
    ULONG i, j;

    for (i = 0; i < Settings->DiskCount; i++)
    {
        PUNATTEND_DISK Disk = &Settings->Disks[i];
        PDISKENTRY DiskEntry = GetDiskByNumber(List, Disk->DiskID);

        if (!DiskEntry)
        {
            DPRINT1("Answer file disk %lu does not exist\n", Disk->DiskID);
            return FALSE;
        }

        if (Disk->WillWipeDisk)
            UnattendWipeDisk(List, DiskEntry);

        for (j = 0; j < Disk->CreateCount; j++)
        {
            if (!UnattendCreatePartition(List, DiskEntry, &Disk->Create[j]))
                return FALSE;
        }

        for (j = 0; j < Disk->ModifyCount; j++)
        {
            PUNATTEND_MODIFY_PARTITION Modify = &Disk->Modify[j];
            PPARTENTRY PartEntry = UnattendGetPartitionByID(DiskEntry, Modify->PartitionID);

            if (!PartEntry)
            {
                DPRINT1("Answer file partition %lu of disk %lu does not exist\n",
                        Modify->PartitionID, Disk->DiskID);
                return FALSE;
            }

            /* The active partition is the system partition of BIOS computers */
            if (Modify->ActiveSpecified && Modify->Active &&
                DiskEntry->DiskStyle == PARTITION_STYLE_MBR &&
                !SetActivePartition(List, PartEntry, List->SystemPartition))
            {
                DPRINT1("Failed to make partition %lu active\n", Modify->PartitionID);
            }

            /* Format and Label are applied when the volume gets formatted */
            if (Modify->Letter || Modify->Extend)
            {
                DPRINT1("ModifyPartition %lu: Letter and Extend are not supported, ignored\n",
                        Modify->Order);
            }
        }
    }

    return TRUE;
}

/**
 * @brief
 * Apply the DiskConfiguration of the answer file, then return the
 * installation partition selected by ImageInstall/OSImage. Returns NULL
 * if there is no usable selection, in which case the user chooses.
 * The disk configuration is applied only once.
 **/
PPARTENTRY
NTAPI
UnattendXmlSelectInstallPartition(
    _In_ PPARTLIST List,
    _Inout_ PUSETUP_DATA pSetupData)
{
    PUNATTEND_WINPE_SETTINGS Settings = pSetupData->UnattendXml;
    PPARTENTRY PartEntry = NULL;

    if (!Settings || pSetupData->UnattendXmlDiskConfigApplied)
        return NULL;
    pSetupData->UnattendXmlDiskConfigApplied = TRUE;

    if (!UnattendApplyDiskConfiguration(List, Settings))
        return NULL;

    if (Settings->InstallToSpecified)
    {
        PDISKENTRY DiskEntry = GetDiskByNumber(List, Settings->InstallToDiskID);
        if (DiskEntry)
            PartEntry = UnattendGetPartitionByID(DiskEntry, Settings->InstallToPartitionID);
        if (!PartEntry)
        {
            DPRINT1("InstallTo disk %lu partition %lu does not exist\n",
                    Settings->InstallToDiskID, Settings->InstallToPartitionID);
        }
    }
    else if (Settings->InstallToAvailablePartition)
    {
        /* The first partition, otherwise the first free space */
        for (PartEntry = GetNextPartition(List, NULL);
             PartEntry;
             PartEntry = GetNextPartition(List, PartEntry))
        {
            if (PartEntry->IsPartitioned && !IsContainerPartition(PartEntry->PartitionType))
                break;
        }
        if (!PartEntry)
        {
            for (PartEntry = GetNextPartition(List, NULL);
                 PartEntry;
                 PartEntry = GetNextPartition(List, PartEntry))
            {
                if (!PartEntry->IsPartitioned && PartEntry->SectorCount.QuadPart != 0)
                    break;
            }
        }
    }

    if (PartEntry && IsContainerPartition(PartEntry->PartitionType))
        PartEntry = NULL;
    return PartEntry;
}

/**
 * @brief
 * Return the formatting the answer file specifies for a partition.
 *
 * @return
 * TRUE if the answer file has a ModifyPartition for this partition. Then
 * *FileSystem is the file system to format it with, or NULL if it must not
 * be formatted, and *Label is the volume label, or NULL.
 **/
BOOLEAN
NTAPI
UnattendXmlGetVolumeFormat(
    _In_ PUSETUP_DATA pSetupData,
    _In_ PPARTENTRY PartEntry,
    _Out_ PCWSTR* FileSystem,
    _Out_ PCWSTR* Label)
{
    PUNATTEND_DISK Disk;
    PUNATTEND_MODIFY_PARTITION Modify = NULL;
    ULONG PartitionID, i;

    *FileSystem = NULL;
    *Label = NULL;

    if (!pSetupData->UnattendXml)
        return FALSE;

    Disk = UnattendXmlGetDisk(pSetupData->UnattendXml, PartEntry->DiskEntry->DiskNumber);
    PartitionID = UnattendGetPartitionID(PartEntry);
    if (!Disk || !PartitionID)
        return FALSE;

    /* The last modification of the partition wins */
    for (i = 0; i < Disk->ModifyCount; i++)
    {
        if (Disk->Modify[i].PartitionID == PartitionID)
            Modify = &Disk->Modify[i];
    }
    if (!Modify)
        return FALSE;

    if (_wcsicmp(Modify->Format, L"NTFS") == 0)
        *FileSystem = L"NTFS";
    else if (_wcsicmp(Modify->Format, L"FAT32") == 0 || _wcsicmp(Modify->Format, L"FAT") == 0)
        *FileSystem = L"FAT"; /* The FAT formatter picks FAT32 according to the size */
    else if (Modify->Format[0])
        DPRINT1("Unsupported Format '%S' for partition %lu\n", Modify->Format, PartitionID);

    if (Modify->Label[0])
        *Label = Modify->Label;
    return TRUE;
}

static VOID
UnattendXmlApplyLocale(
    _Inout_ PUSETUP_DATA pSetupData,
    _In_ PUNATTEND_WINPE_SETTINGS Settings)
{
    PCWSTR Candidates[] =
    {
        Settings->UILanguage, Settings->SystemLocale,
        Settings->UserLocale, Settings->SetupUILanguage
    };
    ULONG i, Lcid, Klid;

    /* ReactOS setup has one locale setting, that selects the language of
     * the installation, its locale and the default keyboard layout */
    for (i = 0; i < _countof(Candidates); i++)
    {
        WCHAR LocaleId[9];

        if (!*Candidates[i] || !NT_SUCCESS(UnattendLocaleToLcid(Candidates[i], &Lcid)))
            continue;

        RtlStringCchPrintfW(LocaleId, _countof(LocaleId), L"%08lx", Lcid);
        if (!IsLanguageAvailable(LocaleId))
        {
            DPRINT1("Locale '%S' (%S) is not available\n", Candidates[i], LocaleId);
            continue;
        }
        RtlStringCchCopyW(pSetupData->LocaleID, _countof(pSetupData->LocaleID), LocaleId);
        break;
    }

    if (*Settings->InputLocale &&
        NT_SUCCESS(UnattendInputLocaleToLayout(Settings->InputLocale, &Klid)))
    {
        RtlStringCchPrintfW(pSetupData->UnattendKeyboardLayout,
                            _countof(pSetupData->UnattendKeyboardLayout),
                            L"%08lx", Klid);
    }
}

/**
 * @brief
 * Look for an answer file with windowsPE settings, in the implicit search
 * order of Windows Setup, and apply them.
 **/
BOOLEAN
CheckXmlUnattendedSetup(
    _Inout_ PUSETUP_DATA pSetupData)
{
    UNATTEND_SEARCH_PATHS Paths;
    PUNATTEND_WINPE_SETTINGS Settings;
    PXML_NODE Root;
    PCWSTR Architecture = UnattendGetNativeArchitecture();
    NTSTATUS Status;

    /* %WINDIR% of the setup environment, and the root of its media */
    Paths.WindowsDirectory = L"\\SystemRoot";
    Paths.SystemDrive = NULL;
    Paths.SetupSourceRoot = pSetupData->SourceRootPath.Buffer;

    if (!UnattendFindAnswerFile(UnattendPassWindowsPE, Architecture, &Paths,
                                pSetupData->UnattendXmlPath,
                                _countof(pSetupData->UnattendXmlPath)))
    {
        return FALSE;
    }

    Status = UnattendLoadAnswerFile(pSetupData->UnattendXmlPath, &Root);
    if (!NT_SUCCESS(Status))
        goto Fail;

    Settings = RtlAllocateHeap(ProcessHeap, HEAP_ZERO_MEMORY, sizeof(*Settings));
    if (!Settings)
    {
        Status = STATUS_NO_MEMORY;
        XmlFreeDocument(Root);
        goto Fail;
    }

    Status = UnattendGetWindowsPESettings(Root, Architecture, Settings);
    XmlFreeDocument(Root);
    if (!NT_SUCCESS(Status))
    {
        RtlFreeHeap(ProcessHeap, 0, Settings);
        goto Fail;
    }

    pSetupData->UnattendXml = Settings;

    /* The partition is selected from the answer file, not by NT numbers */
    pSetupData->DestinationDiskNumber = -1;
    pSetupData->DestinationPartitionNumber = -1;
    pSetupData->AutoPartition = Settings->InstallToAvailablePartition;
    pSetupData->BootLoaderLocation = 2; /* System partition */

    /* Default formatting, used for the installation volume when the answer
     * file does not specify how to format it */
    pSetupData->FormatPartition = 0;
    pSetupData->FsType = 0;

    UnattendXmlApplyLocale(pSetupData, Settings);
    if (!*pSetupData->LocaleID)
        RtlStringCchCopyW(pSetupData->LocaleID, _countof(pSetupData->LocaleID), L"00000409");

    DPRINT1("Running unattended setup from answer file '%S'\n", pSetupData->UnattendXmlPath);
    return TRUE;

Fail:
    DPRINT1("Cannot use answer file '%S' (Status 0x%08lx)\n", pSetupData->UnattendXmlPath, Status);
    *pSetupData->UnattendXmlPath = UNICODE_NULL;
    return FALSE;
}

/**
 * @brief
 * Add the answer file settings that the second stage reads from $winnt$.inf.
 * The Regional Options applet applies the user locale of [Unattend] LocaleID
 * when it runs unattended.
 **/
VOID
UnattendXmlWriteWinntInf(
    _In_ PUSETUP_DATA pSetupData,
    _In_ PINICACHE IniCache)
{
    PUNATTEND_WINPE_SETTINGS Settings = pSetupData->UnattendXml;
    PCWSTR Locales[4];
    PINI_SECTION IniSection;
    WCHAR Buffer[16];
    ULONG Lcid = 0, i;

    if (!Settings)
        return;

    Locales[0] = Settings->UserLocale;
    Locales[1] = Settings->SystemLocale;
    Locales[2] = Settings->UILanguage;
    Locales[3] = Settings->SetupUILanguage;
    for (i = 0; i < ARRAYSIZE(Locales); i++)
    {
        if (*Locales[i] && NT_SUCCESS(UnattendLocaleToLcid(Locales[i], &Lcid)))
            break;
    }
    if (i == ARRAYSIZE(Locales))
        Lcid = wcstoul(pSetupData->LocaleID, NULL, 16);
    if (!Lcid)
        return;

    IniSection = IniAddSection(IniCache, L"Unattend");
    if (!IniSection)
        return;
    RtlStringCchPrintfW(Buffer, ARRAYSIZE(Buffer), L"%04lx", Lcid);
    IniAddKey(IniSection, L"LocaleID", Buffer);
}

/**
 * @brief
 * Cache the answer file to %WINDIR%\Panther\unattend.xml of the new
 * installation, where the later configuration passes find it.
 **/
VOID
UnattendXmlCacheAnswerFile(
    _In_ PUSETUP_DATA pSetupData)
{
    WCHAR Path[MAX_PATH];
    NTSTATUS Status;

    if (!*pSetupData->UnattendXmlPath)
        return;

    Status = CombinePaths(Path, _countof(Path), 2,
                          pSetupData->DestinationPath.Buffer, L"Panther");
    if (!NT_SUCCESS(Status))
        return;
    Status = SetupCreateDirectory(Path);
    if (!NT_SUCCESS(Status) && Status != STATUS_OBJECT_NAME_COLLISION)
    {
        DPRINT1("Cannot create '%S' (Status 0x%08lx)\n", Path, Status);
        return;
    }

    Status = ConcatPaths(Path, _countof(Path), 1, L"unattend.xml");
    if (NT_SUCCESS(Status))
        Status = SetupCopyFile(pSetupData->UnattendXmlPath, Path, FALSE);
    if (!NT_SUCCESS(Status))
        DPRINT1("Cannot cache the answer file to '%S' (Status 0x%08lx)\n", Path, Status);
}

VOID
UnattendXmlFreeSettings(
    _Inout_ PUSETUP_DATA pSetupData)
{
    if (pSetupData->UnattendXml)
    {
        RtlFreeHeap(ProcessHeap, 0, pSetupData->UnattendXml);
        pSetupData->UnattendXml = NULL;
    }
}

/* EOF */
