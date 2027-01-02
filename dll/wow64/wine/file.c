/*
 * WoW64 file functions
 *
 * Copyright 2021 Alexandre Julliard
 * Copyright 2025 Marcin Jabłoński
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */


#include "ros_wow64_private.h"
#ifdef _M_ARM64
#include "arm64/fex.h"
#endif

/*
 * The 64-bit IO_STATUS_BLOCK passed for a 32-bit one. Pointer holds the
 * 32-bit block. The kernel then either fills the 32-bit block itself (I/O
 * completion in this 32-bit process, see IopWriteAsyncUserIosb: it clears
 * Pointer and leaves Information alone) or writes the 64-bit block (a result
 * the service stores directly). Status overlays Pointer, so a zero Pointer
 * cannot tell the two apart, nor say whether the storage is free:
 * Information keeps WOW64_IOSB_UNWRITTEN until the kernel writes the 64-bit
 * block, and State says who owns the storage.
 */
#define WOW64_IOSB_UNWRITTEN (~(ULONG_PTR)0)

#define IOSB_FREE    0  /* unused */
#define IOSB_CALL    1  /* a system call has it */
#define IOSB_PENDING 2  /* the I/O is in flight; free once Pointer is cleared */

typedef struct _WOW64_IOSB_STORAGE
{
    IO_STATUS_BLOCK StatusBlock64;
    LONG State;
    struct _WOW64_IOSB_STORAGE* Next;
} WOW64_IOSB_STORAGE, *PWOW64_IOSB_STORAGE;

static LONG IosbStorageChainSize = 1; 
static WOW64_IOSB_STORAGE IosbStorageHead = { {{0}, 0}, IOSB_FREE, NULL };

/* Take the storage if nobody has it, or its pending I/O has completed */
static
BOOLEAN
ClaimIosbStorage(PWOW64_IOSB_STORAGE Storage)
{
    if (InterlockedCompareExchange(&Storage->State, IOSB_CALL, IOSB_FREE) == IOSB_FREE)
        return TRUE;

    return (Storage->State == IOSB_PENDING &&
            Storage->StatusBlock64.Pointer == NULL &&
            Storage->StatusBlock64.Information == WOW64_IOSB_UNWRITTEN &&
            InterlockedCompareExchange(&Storage->State, IOSB_CALL, IOSB_PENDING) == IOSB_PENDING);
}

static
PIO_STATUS_BLOCK
AllocIosbStorage(PIO_STATUS_BLOCK32 StatusBlock32,
                 PWOW64_IOSB_STORAGE* Result)
{
    PWOW64_IOSB_STORAGE Current = &IosbStorageHead, NewBlock;
    BOOLEAN Accessible = TRUE;
    LONG Size;

    *Result = NULL;

    /* No block: the service fails as it does for a 64-bit caller */
    if (!StatusBlock32)
        return NULL;

    /* The same goes for one that can't be written: the service refuses it */
    _SEH2_TRY
    {
        InterlockedOr((volatile LONG *)&StatusBlock32->Status, 0);
        InterlockedOr((volatile LONG *)&StatusBlock32->Information, 0);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Accessible = FALSE;
    }
    _SEH2_END;
    if (!Accessible)
        return (PIO_STATUS_BLOCK)StatusBlock32;

    while (!ClaimIosbStorage(Current))
    {
        if (Current->Next == NULL)
        {
            NewBlock = RtlAllocateHeap(RtlGetProcessHeap(), 0, sizeof(*NewBlock));
            if (!NewBlock)
                return NULL;
            NewBlock->State = IOSB_CALL;
            NewBlock->Next = NULL;

            while (InterlockedCompareExchangePointer((PVOID volatile *)&Current->Next,
                                                     NewBlock,
                                                     NULL) != NULL)
            {
                Current = Current->Next;
            }

            Size = InterlockedIncrement(&IosbStorageChainSize);
            DPRINT("Appended IOSB Storage %p, chain length: %ld\n", NewBlock, Size);
            Current = NewBlock;
            break;
        }

        Current = Current->Next;
    }

    Current->StatusBlock64.Pointer = StatusBlock32;
    Current->StatusBlock64.Information = WOW64_IOSB_UNWRITTEN;
    *Result = Current;
    return &Current->StatusBlock64;
}

static
void
FreeIosbStorage(PWOW64_IOSB_STORAGE Storage,
                PIO_STATUS_BLOCK32 StatusBlock32,
                NTSTATUS Status)
{
    if (!Storage)
        return;

    if (Status == STATUS_PENDING)
    {
        /* The I/O completion fills the 32-bit block and clears Pointer */
        InterlockedExchange(&Storage->State, IOSB_PENDING);
        return;
    }

    if (Storage->StatusBlock64.Information != WOW64_IOSB_UNWRITTEN)
    {
        /* The kernel wrote the 64-bit block (any status, STATUS_SUCCESS too) */
        StatusBlock32->Information = (ULONG)Storage->StatusBlock64.Information;
        StatusBlock32->Status = Storage->StatusBlock64.Status;
    }
    InterlockedExchange(&Storage->State, IOSB_FREE);
}

/**********************************************************************
 *           wow64_NtCancelIoFile
 */
NTSTATUS WINAPI wow64_NtCancelIoFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtCancelIoFile(handle, AllocIosbStorage(io32, &IosbStorage));
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}

/**********************************************************************
 *           wow64_NtCreateFile
 */
NTSTATUS WINAPI wow64_NtCreateFile(UINT *args)
{
    ULONG *handle_ptr = get_ptr(&args);
    ACCESS_MASK access = get_ulong(&args);
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    LARGE_INTEGER *alloc_size = get_ptr(&args);
    ULONG attributes = get_ulong(&args);
    ULONG sharing = get_ulong(&args);
    ULONG disposition = get_ulong(&args);
    ULONG options = get_ulong(&args);
    void *ea_buffer = get_ptr(&args);
    ULONG ea_length = get_ulong(&args);

    struct object_attr64 attr;
    PWOW64_IOSB_STORAGE IosbStorage;
    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtCreateFile(&handle, access, objattr_32to64_redirect(&attr, attr32),
                           AllocIosbStorage(io32, &IosbStorage), alloc_size, attributes,
                           sharing, disposition, options, ea_buffer, ea_length);
    put_handle(handle_ptr, handle);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtCreateMailslotFile
 */
NTSTATUS WINAPI wow64_NtCreateMailslotFile(UINT *args)
{
    ULONG *handle_ptr = get_ptr(&args);
    ACCESS_MASK access = get_ulong(&args);
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    ULONG options = get_ulong(&args);
    ULONG quota = get_ulong(&args);
    ULONG msg_size = get_ulong(&args);
    LARGE_INTEGER *timeout = get_ptr(&args);

    struct object_attr64 attr;
    PWOW64_IOSB_STORAGE IosbStorage;
    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtCreateMailslotFile(&handle, access, objattr_32to64(&attr, attr32),
                                   AllocIosbStorage(io32, &IosbStorage), options, quota, msg_size, timeout);
    put_handle(handle_ptr, handle);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtCreateNamedPipeFile
 */
NTSTATUS WINAPI wow64_NtCreateNamedPipeFile(UINT *args)
{
    ULONG *handle_ptr = get_ptr(&args);
    ACCESS_MASK access = get_ulong(&args);
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    ULONG sharing = get_ulong(&args);
    ULONG dispo = get_ulong(&args);
    ULONG options = get_ulong(&args);
    ULONG pipe_type = get_ulong(&args);
    ULONG read_mode = get_ulong(&args);
    ULONG completion_mode = get_ulong(&args);
    ULONG max_inst = get_ulong(&args);
    ULONG inbound_quota = get_ulong(&args);
    ULONG outbound_quota = get_ulong(&args);
    LARGE_INTEGER *timeout = get_ptr(&args);

    struct object_attr64 attr;
    PWOW64_IOSB_STORAGE IosbStorage;
    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtCreateNamedPipeFile(&handle, access, objattr_32to64(&attr, attr32),
                                    AllocIosbStorage(io32, &IosbStorage), sharing, dispo, options,
                                    pipe_type, read_mode, completion_mode, max_inst,
                                    inbound_quota, outbound_quota, timeout);
    put_handle(handle_ptr, handle);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtCreatePagingFile
 */
NTSTATUS WINAPI wow64_NtCreatePagingFile(UINT *args)
{
    UNICODE_STRING32 *str32 = get_ptr(&args);
    LARGE_INTEGER *min_size = get_ptr(&args);
    LARGE_INTEGER *max_size = get_ptr(&args);
    ULONG actual_size = get_ulong(&args);

    UNICODE_STRING str;

    return NtCreatePagingFile(unicode_str_32to64(&str, str32), min_size, max_size, actual_size);
}


/**********************************************************************
 *           wow64_NtDeleteFile
 */
NTSTATUS WINAPI wow64_NtDeleteFile(UINT *args)
{
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);

    struct object_attr64 attr;

    return NtDeleteFile(objattr_32to64_redirect(&attr, attr32));
}


/**********************************************************************
 *           wow64_NtDeviceIoControlFile
 */
NTSTATUS WINAPI wow64_NtDeviceIoControlFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    ULONG code = get_ulong(&args);
    void *in_buf = get_ptr(&args);
    ULONG in_len = get_ulong(&args);
    void *out_buf = get_ptr(&args);
    ULONG out_len = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtDeviceIoControlFile(handle, event, io_apc_32to64(apc), apc_ctx,
                                    AllocIosbStorage(io32, &IosbStorage), code, in_buf, in_len, out_buf, out_len);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtFlushBuffersFile
 */
NTSTATUS WINAPI wow64_NtFlushBuffersFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtFlushBuffersFile(handle, AllocIosbStorage(io32, &IosbStorage));
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtFsControlFile
 */
NTSTATUS WINAPI wow64_NtFsControlFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    ULONG code = get_ulong(&args);
    void *in_buf = get_ptr(&args);
    ULONG in_len = get_ulong(&args);
    void *out_buf = get_ptr(&args);
    ULONG out_len = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtFsControlFile(handle, event, io_apc_32to64(apc), apc_ctx,
                              AllocIosbStorage(io32, &IosbStorage), code, in_buf, in_len, out_buf, out_len);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtLockFile
 */
NTSTATUS WINAPI wow64_NtLockFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    LARGE_INTEGER *count = get_ptr(&args);
    ULONG key = get_ulong(&args);

    BOOLEAN dont_wait = get_ulong(&args);
    BOOLEAN exclusive = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtLockFile(handle, event, io_apc_32to64(apc), apc_ctx,
                         AllocIosbStorage(io32, &IosbStorage), offset, count, key, dont_wait, exclusive);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtNotifyChangeDirectoryFile
 */
NTSTATUS WINAPI wow64_NtNotifyChangeDirectoryFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    ULONG filter = get_ulong(&args);
    BOOLEAN subtree = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtNotifyChangeDirectoryFile(handle, event, io_apc_32to64(apc),
                                          apc_ctx, AllocIosbStorage(io32, &IosbStorage),
                                          buffer, len, filter, subtree);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtOpenFile
 */
NTSTATUS WINAPI wow64_NtOpenFile(UINT *args)
{
    ULONG *handle_ptr = get_ptr(&args);
    ACCESS_MASK access = get_ulong(&args);
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    ULONG sharing = get_ulong(&args);
    ULONG options = get_ulong(&args);

    struct object_attr64 attr;
    PWOW64_IOSB_STORAGE IosbStorage;
    HANDLE handle = 0;
    NTSTATUS status;

    *handle_ptr = 0;
    status = NtOpenFile(&handle, access, objattr_32to64_redirect(&attr, attr32),
                         AllocIosbStorage(io32, &IosbStorage), sharing, options);

    put_handle(handle_ptr, handle);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtQueryAttributesFile
 */
NTSTATUS WINAPI wow64_NtQueryAttributesFile(UINT *args)
{
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    FILE_BASIC_INFORMATION *info = get_ptr(&args);

    struct object_attr64 attr;

    return NtQueryAttributesFile(objattr_32to64_redirect(&attr, attr32), info);
}


/**********************************************************************
 *           wow64_NtQueryDirectoryFile
 */
NTSTATUS WINAPI wow64_NtQueryDirectoryFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    FILE_INFORMATION_CLASS class = get_ulong(&args);
    BOOLEAN single_entry = get_ulong(&args);
    UNICODE_STRING32 *mask32 = get_ptr(&args);
    BOOLEAN restart_scan = get_ulong(&args);

    UNICODE_STRING mask;
    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtQueryDirectoryFile(handle, event, io_apc_32to64(apc), apc_ctx,
                                   AllocIosbStorage(io32, &IosbStorage), buffer, len, class, single_entry,
                                   unicode_str_32to64(&mask, mask32), restart_scan);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtQueryEaFile
 */
NTSTATUS WINAPI wow64_NtQueryEaFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    BOOLEAN single_entry = get_ulong(&args);
    void *list = get_ptr(&args);
    ULONG list_len = get_ulong(&args);
    ULONG *index = get_ptr(&args);
    BOOLEAN restart = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtQueryEaFile(handle, AllocIosbStorage(io32, &IosbStorage), buffer, len,
                            single_entry, list, list_len, index, restart);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtQueryFullAttributesFile
 */
NTSTATUS WINAPI wow64_NtQueryFullAttributesFile(UINT *args)
{
    OBJECT_ATTRIBUTES32 *attr32 = get_ptr(&args);
    FILE_NETWORK_OPEN_INFORMATION *info = get_ptr(&args);

    struct object_attr64 attr;

    return NtQueryFullAttributesFile(objattr_32to64_redirect(&attr, attr32), info);
}


/**********************************************************************
 *           wow64_NtQueryInformationFile
 */
NTSTATUS WINAPI wow64_NtQueryInformationFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *info = get_ptr(&args);
    ULONG len = get_ulong(&args);
    FILE_INFORMATION_CLASS class = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtQueryInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), info, len, class);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtQueryVolumeInformationFile
 */
NTSTATUS WINAPI wow64_NtQueryVolumeInformationFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    FS_INFORMATION_CLASS class = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtQueryVolumeInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), buffer, len, class);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtReadFile
 */
NTSTATUS WINAPI wow64_NtReadFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    ULONG *key = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

#ifdef _M_ARM64
    Fex.NotifyReadFile(handle, buffer, len, FALSE, 0);
#endif
    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtReadFile(handle, event, io_apc_32to64(apc), apc_ctx,
                         AllocIosbStorage(io32, &IosbStorage), buffer, len, offset, key);
    io_apc_done(apc, apc_ctx, status);
#ifdef _M_ARM64
    Fex.NotifyReadFile(handle, buffer, len, TRUE, status);
#endif

    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtReadFileScatter
 */
NTSTATUS WINAPI wow64_NtReadFileScatter(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    FILE_SEGMENT_ELEMENT *segments = get_ptr(&args);
    ULONG len = get_ulong(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    ULONG *key = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtReadFileScatter(handle, event, io_apc_32to64(apc), apc_ctx,
                                AllocIosbStorage(io32, &IosbStorage), segments, len, offset, key);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtRemoveIoCompletion
 */
NTSTATUS WINAPI wow64_NtRemoveIoCompletion(UINT *args)
{
    HANDLE handle = get_handle(&args);
    ULONG *key_ptr = get_ptr(&args);
    ULONG *value_ptr = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    LARGE_INTEGER *timeout = get_ptr(&args);

    IO_STATUS_BLOCK io;
    PVOID key, value;
    NTSTATUS status;

    /* The kernel writes the packet's status block as a 64-bit one: this is
     * no I/O request whose 32-bit block it would fill itself. */
    status = NtRemoveIoCompletion(handle, &key, &value, &io, timeout);
    if (!status)
    {
        *key_ptr = PtrToUlong(key);
        *value_ptr = PtrToUlong(value);
        io32->Status = io.Status;
        io32->Information = (ULONG)io.Information;
    }

    return status;
}


/**********************************************************************
 *           wow64_NtSetEaFile
 */
NTSTATUS WINAPI wow64_NtSetEaFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *ptr = get_ptr(&args);
    ULONG len = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtSetEaFile(handle, AllocIosbStorage(io32, &IosbStorage), ptr, len);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtSetInformationFile
 */
NTSTATUS WINAPI wow64_NtSetInformationFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *ptr = get_ptr(&args);
    ULONG len = get_ulong(&args);
    FILE_INFORMATION_CLASS class = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    switch (class)
    {
    case FileBasicInformation:   /* FILE_BASIC_INFORMATION */
    case FilePositionInformation:   /* FILE_POSITION_INFORMATION */
    case FileEndOfFileInformation:   /* FILE_END_OF_FILE_INFORMATION */
    case FilePipeInformation:   /* FILE_PIPE_INFORMATION */
    case FileIoCompletionNotificationInformation:   /* FILE_IO_COMPLETION_NOTIFICATION_INFORMATION */
    case FileIoPriorityHintInformation:   /* FILE_IO_PRIORITY_HINT_INFO */
    case FileValidDataLengthInformation:   /* FILE_VALID_DATA_LENGTH_INFORMATION */
    case FileDispositionInformation:   /* FILE_DISPOSITION_INFORMATION */
    case FileDispositionInformationEx:   /* FILE_DISPOSITION_INFORMATION_EX */
    case FileAllocationInformation: /* FILE_ALLOCATION_INFORMATION */
        status = NtSetInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), ptr, len, class);
        break;

#ifdef __REACTOS__
    case FileMailslotSetInformation:   /* FILE_MAILSLOT_SET_INFORMATION: a pointer to the timeout */
        if (len >= sizeof(ULONG))
        {
            FILE_MAILSLOT_SET_INFORMATION info;

            info.ReadTimeout = ULongToPtr( *(ULONG *)ptr );
            status = NtSetInformationFile( handle, AllocIosbStorage(io32, &IosbStorage), &info, sizeof(info), class );
        }
        else status = io32->Status = STATUS_INFO_LENGTH_MISMATCH;
        break;
#endif

    case FileRenameInformation:   /* FILE_RENAME_INFORMATION */
    case FileRenameInformationEx:   /* FILE_RENAME_INFORMATION */
    case FileLinkInformation:   /* FILE_LINK_INFORMATION */
    case FileLinkInformationEx:   /* FILE_LINK_INFORMATION */
        if (len >= sizeof(FILE_RENAME_INFORMATION32))
        {
            OBJECT_ATTRIBUTES attr;
            UNICODE_STRING name;
            FILE_RENAME_INFORMATION32 *info32 = ptr;
            FILE_RENAME_INFORMATION *info;
            ULONG size;

            name.Buffer = info32->FileName;
            name.Length = info32->FileNameLength;
            InitializeObjectAttributes(&attr, &name, 0, LongToHandle(info32->RootDirectory), 0);
            GetFileRedirect(&attr);
            size = offsetof(FILE_RENAME_INFORMATION, FileName[name.Length/sizeof(WCHAR)]);
            info = Wow64AllocateTemp(size);
#ifdef __REACTOS__
            info->Flags = info32->Flags; /* All of them for the Ex classes; the memory isn't cleared */
#else
            info->ReplaceIfExists = info32->Flags;
#endif
            info->RootDirectory   = attr.RootDirectory;
            info->FileNameLength  = name.Length;
            memcpy(info->FileName, name.Buffer, info->FileNameLength);
            status = NtSetInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), info, size, class);
        }
        else return STATUS_INVALID_PARAMETER_3;
        break;

    case FileCompletionInformation:   /* FILE_COMPLETION_INFORMATION */
        if (len >= sizeof(FILE_COMPLETION_INFORMATION32))
        {
            FILE_COMPLETION_INFORMATION32 *info32 = ptr;
            FILE_COMPLETION_INFORMATION info;

            info.Port = LongToHandle(info32->CompletionPort);
            info.Key  = UlongToPtr(info32->CompletionKey);
            status = NtSetInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), &info, sizeof(info), class);
        }
        else return STATUS_INVALID_PARAMETER_3;
        break;

    default:
        FIXME("unsupported class %u\n", class);
        return STATUS_INVALID_INFO_CLASS;
        break;
    }
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtSetVolumeInformationFile
 */
NTSTATUS WINAPI wow64_NtSetVolumeInformationFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *ptr = get_ptr(&args);
    ULONG len = get_ulong(&args);
    FS_INFORMATION_CLASS class = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtSetVolumeInformationFile(handle, AllocIosbStorage(io32, &IosbStorage), ptr, len, class);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtUnlockFile
 */
NTSTATUS WINAPI wow64_NtUnlockFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    LARGE_INTEGER *count = get_ptr(&args);
    ULONG key = get_ulong(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;

    status = NtUnlockFile(handle, AllocIosbStorage(io32, &IosbStorage), offset, count, key);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtWriteFile
 */
NTSTATUS WINAPI wow64_NtWriteFile(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    void *buffer = get_ptr(&args);
    ULONG len = get_ulong(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    ULONG *key = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtWriteFile(handle, event, io_apc_32to64(apc), apc_ctx,
                          AllocIosbStorage(io32, &IosbStorage), buffer, len, offset, key);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtWriteFileGather
 */
NTSTATUS WINAPI wow64_NtWriteFileGather(UINT *args)
{
    HANDLE handle = get_handle(&args);
    HANDLE event = get_handle(&args);
    ULONG apc = get_ulong(&args);
    ULONG apc_param = get_ulong(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);
    FILE_SEGMENT_ELEMENT *segments = get_ptr(&args);
    ULONG len = get_ulong(&args);
    LARGE_INTEGER *offset = get_ptr(&args);
    ULONG *key = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage;
    NTSTATUS status;
    void *apc_ctx;

    apc_ctx = io_apc_param_32to64(apc, apc_param, io32);
    status = NtWriteFileGather(handle, event, io_apc_32to64(apc), apc_ctx,
                                AllocIosbStorage(io32, &IosbStorage), segments, len, offset, key);
    io_apc_done(apc, apc_ctx, status);
    FreeIosbStorage(IosbStorage, io32, status);

    return status;
}


/**********************************************************************
 *           wow64_NtCancelIoFileEx
 */
NTSTATUS WINAPI wow64_NtCancelIoFileEx(UINT *args)
{
    HANDLE handle = get_handle(&args);
    IO_STATUS_BLOCK32 *io_ptr = get_ptr(&args);
    IO_STATUS_BLOCK32 *io32 = get_ptr(&args);

    PWOW64_IOSB_STORAGE IosbStorage, Request;
    BOOLEAN Found = FALSE;
    NTSTATUS status;

    if (!io_ptr)
    {
        status = NtCancelIoFileEx(handle, NULL, AllocIosbStorage(io32, &IosbStorage));
        FreeIosbStorage(IosbStorage, io32, status);
        return status;
    }

    /* A request in flight is known by the 64-bit block that stands for its
     * 32-bit one. Several requests can name the same 32-bit block, and all
     * of them are cancelled. */
    for (Request = &IosbStorageHead; Request; Request = Request->Next)
    {
        if (Request->State == IOSB_FREE ||
            Request->StatusBlock64.Pointer != io_ptr)
        {
            continue;
        }

        status = NtCancelIoFileEx(handle, &Request->StatusBlock64,
                                  AllocIosbStorage(io32, &IosbStorage));
        FreeIosbStorage(IosbStorage, io32, status);
        if (NT_SUCCESS(status))
            Found = TRUE;
        else if (status != STATUS_NOT_FOUND)
            return status;
    }

    status = Found ? STATUS_SUCCESS : STATUS_NOT_FOUND;
    io32->Status = status;
    io32->Information = 0;
    return status;
}


/**********************************************************************
 *           wow64_NtRemoveIoCompletionEx
 */
NTSTATUS WINAPI wow64_NtRemoveIoCompletionEx(UINT *args)
{
    HANDLE handle = get_handle(&args);
    FILE_IO_COMPLETION_INFORMATION32 *info32 = get_ptr(&args);
    ULONG count = get_ulong(&args);
    ULONG *written = get_ptr(&args);
    LARGE_INTEGER *timeout = get_ptr(&args);
    BOOLEAN alertable = get_ulong(&args);

    NTSTATUS status;
    ULONG i;
    FILE_IO_COMPLETION_INFORMATION *info;

    if (!count) return STATUS_INVALID_PARAMETER;

    info = Wow64AllocateTemp(count * sizeof(*info));

    status = NtRemoveIoCompletionEx(handle, info, count, written, timeout, alertable);
    if (status == STATUS_SUCCESS)
    {
        for (i = 0; i < *written; i++)
        {
            info32[i].CompletionKey             = PtrToUlong(info[i].KeyContext);
            info32[i].CompletionValue           = PtrToUlong(info[i].ApcContext);
            info32[i].IoStatusBlock.Status      = info[i].IoStatusBlock.Status;
            info32[i].IoStatusBlock.Information = (ULONG)info[i].IoStatusBlock.Information;
        }
    }
    return status;
}
