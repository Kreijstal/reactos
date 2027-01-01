/*
* COPYRIGHT:        See COPYRIGHT.TXT
* PROJECT:          Ext2 File System Driver for Windows >= NT
* FILE:             ea.c
* PROGRAMMER:       Matt Wu <mattwu@163.com>  Kaho Ng <ngkaho1234@gmail.com>
* HOMEPAGE:         http://www.ext2fsd.com
* UPDATE HISTORY:
*/

/* INCLUDES *****************************************************************/

#include "ext2fs.h"
#include <linux/ext4_xattr.h>

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, Ext2QueryEa)
#pragma alloc_text(PAGE, Ext2QueryEaSize)
#pragma alloc_text(PAGE, Ext2ApplyEaList)
#pragma alloc_text(PAGE, Ext2SetEa)
#pragma alloc_text(PAGE, Ext2IsEaNameValid)
#endif

/*
 * Linux keeps the attributes of programs in the "user" name space, only these are
 * visible as EAs. The names stay as they are, but Windows programs can expect that
 * upper and lower case make no difference.
 */

static BOOLEAN
Ext2IsSameEaName(
    IN PCSTR    Name1,
    IN PCSTR    Name2,
    IN ULONG    Length
)
{
    while (Length--) {
        if (RtlUpperChar(*Name1++) != RtlUpperChar(*Name2++))
            return FALSE;
    }
    return TRUE;
}

static struct ext4_xattr_item *
Ext2NextEa(
    IN struct ext4_xattr_ref   *XattrRef,
    IN struct ext4_xattr_item  *Previous
)
{
    struct list_head *Node = Previous ? Previous->list_node.next : XattrRef->ordered_list.next;

    for (; Node != &XattrRef->ordered_list; Node = Node->next) {
        struct ext4_xattr_item *Item = list_entry(Node, struct ext4_xattr_item, list_node);

        if (Item->name_index == EXT4_XATTR_INDEX_USER && Item->data_size <= MAXUSHORT)
            return Item;
    }
    return NULL;
}

/* The name with the same case wins */
static struct ext4_xattr_item *
Ext2FindEa(
    IN struct ext4_xattr_ref   *XattrRef,
    IN PCSTR                    Name,
    IN ULONG                    NameLength
)
{
    struct ext4_xattr_item *Item, *Found = NULL;

    for (Item = Ext2NextEa(XattrRef, NULL); Item; Item = Ext2NextEa(XattrRef, Item)) {
        if (Item->name_len != NameLength)
            continue;
        if (RtlCompareMemory(Item->name, Name, NameLength) == NameLength)
            return Item;
        if (!Found && Ext2IsSameEaName(Item->name, Name, NameLength))
            Found = Item;
    }
    return Found;
}

/* Collects the FILE_FULL_EA_INFORMATION entries in the buffer of the caller */
typedef struct _EXT2_EA_OUTPUT {
    PUCHAR  Buffer;
    ULONG   Length;
    ULONG   Used;       /* up to the end of the last entry */
    ULONG   Last;       /* offset of the last entry */
    ULONG   Count;
} EXT2_EA_OUTPUT, *PEXT2_EA_OUTPUT;

static BOOLEAN
Ext2AddEa(
    IN PEXT2_EA_OUTPUT  Output,
    IN PCSTR            Name,
    IN UCHAR            NameLength,
    IN PVOID            Value,
    IN USHORT           ValueLength
)
{
    PFILE_FULL_EA_INFORMATION FullEa;
    ULONG Start = ALIGN_UP(Output->Used, ULONG);
    ULONG Size = FIELD_OFFSET(FILE_FULL_EA_INFORMATION, EaName) + NameLength + 1 + ValueLength;

    if (Start > Output->Length || Size > Output->Length - Start)
        return FALSE;

    if (Output->Count != 0) {
        RtlZeroMemory(Output->Buffer + Output->Used, Start - Output->Used);
        FullEa = (PFILE_FULL_EA_INFORMATION)(Output->Buffer + Output->Last);
        FullEa->NextEntryOffset = Start - Output->Last;
    }

    FullEa = (PFILE_FULL_EA_INFORMATION)(Output->Buffer + Start);
    FullEa->NextEntryOffset = 0;
    FullEa->Flags = 0;
    FullEa->EaNameLength = NameLength;
    FullEa->EaValueLength = ValueLength;
    RtlCopyMemory(FullEa->EaName, Name, NameLength);
    FullEa->EaName[NameLength] = ANSI_NULL;
    if (ValueLength != 0)
        RtlCopyMemory(FullEa->EaName + NameLength + 1, Value, ValueLength);

    Output->Last = Start;
    Output->Used = Start + Size;
    Output->Count++;
    return TRUE;
}

NTSTATUS
Ext2QueryEaSize(
    IN PEXT2_IRP_CONTEXT    IrpContext,
    IN PEXT2_VCB            Vcb,
    IN PEXT2_MCB            Mcb,
    OUT PULONG              EaSize
)
{
    struct ext4_xattr_ref   XattrRef;
    struct ext4_xattr_item *Item;
    ULONG                   Size = 0;
    NTSTATUS                Status;

    Status = Ext2WinntError(ext4_fs_get_xattr_ref(IrpContext, Vcb, Mcb, &XattrRef));
    if (!NT_SUCCESS(Status))
        return Status;

    /* The size of the packed list: a length, then flags, lengths, name and value of each EA */
    for (Item = Ext2NextEa(&XattrRef, NULL); Item; Item = Ext2NextEa(&XattrRef, Item))
        Size += 1 + 1 + 2 + (ULONG)Item->name_len + 1 + (ULONG)Item->data_size;
    if (Size != 0)
        Size += sizeof(ULONG);

    ext4_fs_put_xattr_ref(&XattrRef);
    *EaSize = Size;
    return STATUS_SUCCESS;
}

/* EAs are attributes of files and directories, not of volumes or the driver itself */
static BOOLEAN
Ext2IsEaObject(
    IN PEXT2_IRP_CONTEXT    IrpContext
)
{
    PEXT2_FCB   Fcb = IrpContext->Fcb;

    return !IsExt2FsDevice(IrpContext->DeviceObject) &&
           Fcb != NULL && IrpContext->Ccb != NULL &&
           Fcb->Identifier.Type == EXT2FCB &&
           Fcb->Identifier.Size == sizeof(EXT2_FCB) &&
           Fcb->Mcb != NULL;
}

/* All names of the list in the order of the caller, also those the file does not have */
static NTSTATUS
Ext2QueryEaList(
    IN struct ext4_xattr_ref   *XattrRef,
    IN PUCHAR                   EaList,
    IN ULONG                    EaListLength,
    IN BOOLEAN                  ReturnSingleEntry,
    IN PEXT2_EA_OUTPUT          Output
)
{
    ULONG Offset = 0;

    for (;;) {

        PFILE_GET_EA_INFORMATION GetEa = (PFILE_GET_EA_INFORMATION)(EaList + Offset);
        struct ext4_xattr_item *Item;
        ULONG Remaining = EaListLength - Offset;
        OEM_STRING Name;

        if (Remaining < FIELD_OFFSET(FILE_GET_EA_INFORMATION, EaName) ||
            Remaining < (ULONG)FIELD_OFFSET(FILE_GET_EA_INFORMATION, EaName) + GetEa->EaNameLength) {
            return STATUS_EA_LIST_INCONSISTENT;
        }

        Name.Length = Name.MaximumLength = GetEa->EaNameLength;
        Name.Buffer = GetEa->EaName;
        if (!Ext2IsEaNameValid(Name))
            return STATUS_INVALID_EA_NAME;

        /* An EA that does not exist is returned with an empty value */
        Item = Ext2FindEa(XattrRef, GetEa->EaName, GetEa->EaNameLength);
        if (!Ext2AddEa(Output, GetEa->EaName, GetEa->EaNameLength,
                       Item ? Item->data : NULL, Item ? (USHORT)Item->data_size : 0)) {
            return Output->Count ? STATUS_BUFFER_OVERFLOW : STATUS_BUFFER_TOO_SMALL;
        }

        if (ReturnSingleEntry || GetEa->NextEntryOffset == 0)
            return STATUS_SUCCESS;
        if (GetEa->NextEntryOffset > Remaining ||
            GetEa->NextEntryOffset != ALIGN_UP(GetEa->NextEntryOffset, ULONG)) {
            return STATUS_EA_LIST_INCONSISTENT;
        }
        Offset += GetEa->NextEntryOffset;
    }
}

/* The EAs from *Index on, the first one has the number 1. *Index becomes the next one to return. */
static NTSTATUS
Ext2QueryEaIndex(
    IN struct ext4_xattr_ref   *XattrRef,
    IN BOOLEAN                  IndexSpecified,
    IN BOOLEAN                  ReturnSingleEntry,
    IN OUT PULONG               Index,
    IN PEXT2_EA_OUTPUT          Output
)
{
    struct ext4_xattr_item *Item = Ext2NextEa(XattrRef, NULL);
    ULONG Number;

    if (!Item)
        return STATUS_NO_EAS_ON_FILE;

    if (IndexSpecified && *Index == 0)
        return STATUS_NONEXISTENT_EA_ENTRY;

    for (Number = 1; Item && Number < *Index; Number++)
        Item = Ext2NextEa(XattrRef, Item);

    if (!Item)
        return (IndexSpecified && Number != *Index) ? STATUS_NONEXISTENT_EA_ENTRY : STATUS_NO_MORE_EAS;

    for (; Item; Item = Ext2NextEa(XattrRef, Item)) {

        if (!Ext2AddEa(Output, Item->name, (UCHAR)Item->name_len,
                       Item->data, (USHORT)Item->data_size)) {
            *Index = Number;
            return Output->Count ? STATUS_BUFFER_OVERFLOW : STATUS_BUFFER_TOO_SMALL;
        }
        Number++;
        if (ReturnSingleEntry)
            break;
    }

    *Index = Number;
    return STATUS_SUCCESS;
}

NTSTATUS
Ext2QueryEa (
    IN PEXT2_IRP_CONTEXT    IrpContext
)
{
    PIRP                    Irp = IrpContext->Irp;
    PEXTENDED_IO_STACK_LOCATION IrpSp;
    PEXT2_FCB               Fcb = IrpContext->Fcb;
    PEXT2_CCB               Ccb = IrpContext->Ccb;
    PEXT2_VCB               Vcb;

    BOOLEAN                 MainResourceAcquired = FALSE;
    BOOLEAN                 XattrRefAcquired = FALSE;
    BOOLEAN                 IndexSpecified;
    BOOLEAN                 ReturnSingleEntry;

    struct ext4_xattr_ref   XattrRef;
    EXT2_EA_OUTPUT          Output = { 0 };
    ULONG                   Index;
    NTSTATUS                Status = STATUS_UNSUCCESSFUL;

    _SEH2_TRY {

        Irp->IoStatus.Information = 0;

        if (!Ext2IsEaObject(IrpContext)) {
            Status = STATUS_INVALID_PARAMETER;
            _SEH2_LEAVE;
        }

        Vcb = Fcb->Vcb;
        IrpSp = (PEXTENDED_IO_STACK_LOCATION)IoGetCurrentIrpStackLocation(Irp);
        ReturnSingleEntry = BooleanFlagOn(IrpSp->Flags, SL_RETURN_SINGLE_ENTRY);
        IndexSpecified = BooleanFlagOn(IrpSp->Flags, SL_INDEX_SPECIFIED);

        Output.Length = IrpSp->Parameters.QueryEa.Length;
        Output.Buffer = Ext2GetUserBuffer(Irp);
        if (!Output.Buffer && Output.Length != 0) {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            _SEH2_LEAVE;
        }

        //
        // We do not allow multiple instance gaining EA access to the same file
        //
        if (!ExAcquireResourceExclusiveLite(
                &Fcb->MainResource,
                IsFlagOn(IrpContext->Flags, IRP_CONTEXT_FLAG_WAIT))) {
            Status = STATUS_PENDING;
            _SEH2_LEAVE;
        }
        MainResourceAcquired = TRUE;

        Status = Ext2WinntError(ext4_fs_get_xattr_ref(IrpContext, Vcb, Fcb->Mcb, &XattrRef));
        if (!NT_SUCCESS(Status))
            _SEH2_LEAVE;
        XattrRefAcquired = TRUE;

        if (IrpSp->Parameters.QueryEa.EaList != NULL) {

            Status = Ext2QueryEaList(&XattrRef,
                                     (PUCHAR)IrpSp->Parameters.QueryEa.EaList,
                                     IrpSp->Parameters.QueryEa.EaListLength,
                                     ReturnSingleEntry,
                                     &Output);

        } else if (IndexSpecified) {

            Index = IrpSp->Parameters.QueryEa.EaIndex;
            Status = Ext2QueryEaIndex(&XattrRef, TRUE, ReturnSingleEntry, &Index, &Output);
            if (Status == STATUS_SUCCESS || Status == STATUS_BUFFER_OVERFLOW)
                Ccb->EaIndex = Index;

        } else {

            Index = BooleanFlagOn(IrpSp->Flags, SL_RESTART_SCAN) ? 1 : max(Ccb->EaIndex, 1);
            Status = Ext2QueryEaIndex(&XattrRef, FALSE, ReturnSingleEntry, &Index, &Output);
            Ccb->EaIndex = Index;
        }

    } _SEH2_FINALLY {

        if (XattrRefAcquired)
            ext4_fs_put_xattr_ref(&XattrRef);

        if (MainResourceAcquired)
            ExReleaseResourceLite(&Fcb->MainResource);

        if (!_SEH2_AbnormalTermination()) {
            if (Status == STATUS_PENDING || Status == STATUS_CANT_WAIT) {
                Status = Ext2QueueRequest(IrpContext);
            } else {
                if (Status == STATUS_SUCCESS || Status == STATUS_BUFFER_OVERFLOW)
                    Irp->IoStatus.Information = Output.Used;
                Ext2CompleteIrpContext(IrpContext, Status);
            }
        }
    } _SEH2_END;

    return Status;
}

BOOLEAN
Ext2IsEaNameValid(
	IN OEM_STRING Name
)
{
	ULONG Index;
	UCHAR Char;

	//
	//  Empty names are not valid
	//

	if (Name.Length == 0)
		return FALSE;

	//
	// Do not allow EA name longer than 255 bytes
	//
	if (Name.Length > 255)
		return FALSE;

	for (Index = 0; Index < (ULONG)Name.Length; Index += 1) {

		Char = Name.Buffer[Index];

		//
		//  Skip over and Dbcs chacters
		//
		if (FsRtlIsLeadDbcsCharacter(Char)) {

			if (Index == (ULONG)(Name.Length - 1))
				return FALSE;
			Index += 1;
			continue;
		}

		//
		//  Make sure this character is legal, and if a wild card, that
		//  wild cards are permissible.
		//
		if (!FsRtlIsAnsiCharacterLegalFat(Char, FALSE))
			return FALSE;

	}

	return TRUE;
}

/*
 * Changes the attributes in memory: an EA replaces the one with the same name, an EA
 * without a value removes it, and all the others stay. IoCheckEaBufferValidity has
 * checked the list. The caller writes the result to the disk or drops it.
 */
NTSTATUS
Ext2ApplyEaList(
    IN struct ext4_xattr_ref       *XattrRef,
    IN PFILE_FULL_EA_INFORMATION    EaList,
    OUT PULONG_PTR                  ErrorOffset
)
{
    PFILE_FULL_EA_INFORMATION FullEa;
    NTSTATUS Status = STATUS_SUCCESS;

    for (FullEa = EaList; ;
         FullEa = (PFILE_FULL_EA_INFORMATION)((PUCHAR)FullEa + FullEa->NextEntryOffset)) {

        struct ext4_xattr_item *Item;
        OEM_STRING Name;

        Name.Length = Name.MaximumLength = FullEa->EaNameLength;
        Name.Buffer = FullEa->EaName;
        if (!Ext2IsEaNameValid(Name)) {
            *ErrorOffset = (PUCHAR)FullEa - (PUCHAR)EaList;
            return STATUS_INVALID_EA_NAME;
        }

        Item = Ext2FindEa(XattrRef, Name.Buffer, Name.Length);
        if (Item) {
            ext4_fs_remove_xattr(XattrRef, EXT4_XATTR_INDEX_USER, Item->name, Item->name_len);
        }

        if (FullEa->EaValueLength != 0) {
            Status = Ext2WinntError(ext4_fs_set_xattr(XattrRef,
                                                      EXT4_XATTR_INDEX_USER,
                                                      Name.Buffer,
                                                      Name.Length,
                                                      FullEa->EaName + FullEa->EaNameLength + 1,
                                                      FullEa->EaValueLength,
                                                      FALSE));
            if (!NT_SUCCESS(Status)) {
                /* There is room for one block of attributes only */
                if (Status == STATUS_DISK_FULL)
                    Status = STATUS_EA_TOO_LARGE;
                *ErrorOffset = (PUCHAR)FullEa - (PUCHAR)EaList;
                return Status;
            }
        }

        if (FullEa->NextEntryOffset == 0)
            return STATUS_SUCCESS;
    }
}

NTSTATUS
Ext2SetEa (
    IN PEXT2_IRP_CONTEXT    IrpContext
)
{
    PIRP                    Irp = IrpContext->Irp;
    PEXTENDED_IO_STACK_LOCATION IrpSp;
    PEXT2_FCB               Fcb = IrpContext->Fcb;
    PEXT2_VCB               Vcb = NULL;
    PEXT2_MCB               Mcb = NULL;

    BOOLEAN                 MainResourceAcquired = FALSE;
    BOOLEAN                 XattrRefAcquired = FALSE;

    struct ext4_xattr_ref   XattrRef;
    PFILE_FULL_EA_INFORMATION EaList;
    LARGE_INTEGER           SysTime;
    ULONG_PTR               ErrorOffset = 0;
    ULONG                   Offset = 0;
    NTSTATUS                Status = STATUS_UNSUCCESSFUL;

    _SEH2_TRY {

        Irp->IoStatus.Information = 0;

        if (!Ext2IsEaObject(IrpContext)) {
            Status = STATUS_INVALID_PARAMETER;
            _SEH2_LEAVE;
        }

        Vcb = Fcb->Vcb;
        Mcb = Fcb->Mcb;
        IrpSp = (PEXTENDED_IO_STACK_LOCATION)IoGetCurrentIrpStackLocation(Irp);

        if (IsVcbReadOnly(Vcb)) {
            Status = STATUS_MEDIA_WRITE_PROTECTED;
            _SEH2_LEAVE;
        }

        //
        // The I/O manager always gives us a copy, the caller can change his own buffer
        // at any time.
        //
        EaList = Irp->AssociatedIrp.SystemBuffer;
        if (EaList == NULL) {
            Status = STATUS_INVALID_PARAMETER;
            _SEH2_LEAVE;
        }

        Status = IoCheckEaBufferValidity(EaList, IrpSp->Parameters.SetEa.Length, &Offset);
        if (!NT_SUCCESS(Status)) {
            ErrorOffset = Offset;
            _SEH2_LEAVE;
        }

        //
        // We do not allow multiple instance gaining EA access to the same file
        //
        if (!ExAcquireResourceExclusiveLite(
                &Fcb->MainResource,
                IsFlagOn(IrpContext->Flags, IRP_CONTEXT_FLAG_WAIT))) {
            Status = STATUS_PENDING;
            _SEH2_LEAVE;
        }
        MainResourceAcquired = TRUE;

        Status = Ext2WinntError(ext4_fs_get_xattr_ref(IrpContext, Vcb, Mcb, &XattrRef));
        if (!NT_SUCCESS(Status))
            _SEH2_LEAVE;
        XattrRefAcquired = TRUE;

        Status = Ext2ApplyEaList(&XattrRef, EaList, &ErrorOffset);
        if (NT_SUCCESS(Status) && XattrRef.dirty) {
            KeQuerySystemTime(&SysTime);
            Mcb->Inode.i_ctime = Ext2LinuxTime(SysTime);
        }

    } _SEH2_FINALLY {

        if (XattrRefAcquired) {
            if (NT_SUCCESS(Status) && !_SEH2_AbnormalTermination()) {
                Status = Ext2WinntError(ext4_fs_put_xattr_ref(&XattrRef));
            } else {
                XattrRef.dirty = FALSE;
                ext4_fs_put_xattr_ref(&XattrRef);
            }
        }

        if (MainResourceAcquired)
            ExReleaseResourceLite(&Fcb->MainResource);

        if (!_SEH2_AbnormalTermination()) {
            if (Status == STATUS_PENDING || Status == STATUS_CANT_WAIT) {
                Status = Ext2QueueRequest(IrpContext);
            } else {
                if (NT_SUCCESS(Status)) {
                    Ext2NotifyReportChange(IrpContext,
                                           Vcb,
                                           Mcb,
                                           FILE_NOTIFY_CHANGE_EA,
                                           FILE_ACTION_MODIFIED);
                }
                Irp->IoStatus.Information = ErrorOffset;
                Ext2CompleteIrpContext(IrpContext, Status);
            }
        }
    } _SEH2_END;

    return Status;
}
