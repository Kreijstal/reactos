/*
 * COPYRIGHT:       See COPYING in the top level directory
 * PROJECT:         ReactOS system libraries
 * PURPOSE:         Vista functions
 * PROGRAMMER:      Thomas Weidenmueller <w3seek@reactos.com>
 */

/* INCLUDES *******************************************************************/

#include <k32_vista.h>

#if _WIN32_WINNT != _WIN32_WINNT_VISTA
#error "This file must be compiled with _WIN32_WINNT == _WIN32_WINNT_VISTA"
#endif

// This is defined only in ntifs.h
#define REPARSE_DATA_BUFFER_HEADER_SIZE   FIELD_OFFSET(REPARSE_DATA_BUFFER, GenericReparseBuffer)

#define NDEBUG
#include <debug.h>

/* PUBLIC FUNCTIONS ***********************************************************/

/*
 * @implemented
 */
BOOL
WINAPI
QueryFullProcessImageNameW(
    _In_ HANDLE hProcess,
    _In_ DWORD dwFlags,
    _Out_writes_to_(*lpdwSize, *lpdwSize) LPWSTR lpExeName,
    _Inout_ PDWORD lpdwSize)
{
    BOOL bRet = FALSE;
    DWORD dwBufferSize;
    PUNICODE_STRING pBuffer;
    NTSTATUS Status;

    if (dwFlags & ~PROCESS_NAME_NATIVE)
    {
        BaseSetLastNTError(STATUS_INVALID_PARAMETER_2);
        return FALSE;
    }

    dwBufferSize = sizeof(UNICODE_STRING) + *lpdwSize * sizeof(WCHAR);
    pBuffer = (PUNICODE_STRING)RtlAllocateHeap(RtlGetProcessHeap(), 0, dwBufferSize);
    if (!pBuffer)
    {
        BaseSetLastNTError(STATUS_NO_MEMORY);
        return FALSE;
    }

    Status = NtQueryInformationProcess(hProcess,
                                       (dwFlags & PROCESS_NAME_NATIVE) ? ProcessImageFileName : ProcessImageFileNameWin32,
                                       pBuffer,
                                       dwBufferSize,
                                       NULL);
    if (NT_SUCCESS(Status))
    {
        DWORD dwCch = pBuffer->Length / sizeof(WCHAR);
        if (dwCch >= *lpdwSize)
        {
            BaseSetLastNTError(STATUS_BUFFER_TOO_SMALL);
        }
        else
        {
            RtlCopyMemory(lpExeName, pBuffer->Buffer, pBuffer->Length);
            lpExeName[dwCch] = UNICODE_NULL;
            *lpdwSize = dwCch;
            bRet = TRUE;
        }
    }
    else
    {
        if (Status == STATUS_INFO_LENGTH_MISMATCH)
            Status = STATUS_BUFFER_TOO_SMALL;
        BaseSetLastNTError(Status);
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, pBuffer);
    return bRet;
}


/*
 * @implemented
 */
BOOL
WINAPI
QueryFullProcessImageNameA(
    _In_ HANDLE hProcess,
    _In_ DWORD dwFlags,
    _Out_writes_to_(*lpdwSize, *lpdwSize) LPSTR lpExeName,
    _Inout_ PDWORD lpdwSize)
{
    BOOL bRet = FALSE;
    DWORD dwSize;
    PWSTR pszFullName;

    dwSize = *lpdwSize;
    pszFullName = (PWSTR)RtlAllocateHeap(RtlGetProcessHeap(), 0, dwSize * sizeof(WCHAR));
    if (!pszFullName)
    {
        BaseSetLastNTError(STATUS_NO_MEMORY);
        return FALSE;
    }

    if (QueryFullProcessImageNameW(hProcess, dwFlags, pszFullName, &dwSize))
    {
        INT iCch;
        iCch = WideCharToMultiByte(CP_ACP,
                                   WC_NO_BEST_FIT_CHARS,
                                   pszFullName,
                                   dwSize + 1,
                                   lpExeName,
                                   *lpdwSize,
                                   NULL,
                                   NULL);
        if (iCch)
        {
            *lpdwSize = iCch - 1;
            bRet = TRUE;
        }
    }

    RtlFreeHeap(RtlGetProcessHeap(), 0, pszFullName);
    return bRet;
}


/*
 * Application restart and recovery registration.
 *
 * Windows keeps a process' registration behind PEB->WerRegistrationData, so
 * that Windows Error Reporting and GetApplicationRestartSettings or
 * GetApplicationRecoveryCallback can read it from another process. We do the
 * same; the layout of the block is our own.
 */

typedef struct _K32_WER_REGISTRATION
{
    ULONG Size;
    BOOLEAN RestartRegistered;
    BOOLEAN RecoveryRegistered;
    DWORD RestartFlags;
    DWORD ReportingFlags;
    APPLICATION_RECOVERY_CALLBACK RecoveryCallback;
    PVOID RecoveryParameter;
    DWORD PingInterval;
    DWORD RecoveryFlags;
    WCHAR CommandLine[RESTART_MAX_CMD_LINE];
} K32_WER_REGISTRATION, *PK32_WER_REGISTRATION;

#define K32_RESTART_VALID_FLAGS \
    (RESTART_NO_CRASH | RESTART_NO_HANG | RESTART_NO_PATCH | RESTART_NO_REBOOT)

/* Returns the registration block of the current process, creating it when
 * Create is TRUE. The caller holds the PEB lock. */
static
PK32_WER_REGISTRATION
K32GetWerRegistration(
    _In_ BOOLEAN Create)
{
    PPEB Peb = NtCurrentPeb();
    PK32_WER_REGISTRATION Registration = Peb->WerRegistrationData;

    if (!Registration && Create)
    {
        Registration = RtlAllocateHeap(RtlGetProcessHeap(),
                                       HEAP_ZERO_MEMORY,
                                       sizeof(*Registration));
        if (Registration)
        {
            Registration->Size = sizeof(*Registration);
            Peb->WerRegistrationData = Registration;
        }
    }

    return Registration;
}

/* Copies the registration block of hProcess into Registration. Returns
 * HRESULT_FROM_WIN32(ERROR_NOT_FOUND) if the process has none. */
static
HRESULT
K32ReadWerRegistration(
    _In_ HANDLE hProcess,
    _Out_ PK32_WER_REGISTRATION Registration)
{
    PROCESS_BASIC_INFORMATION BasicInfo;
    ULONG_PTR Wow64Peb;
    PVOID RemoteRegistration;
    NTSTATUS Status;

    Status = NtQueryInformationProcess(hProcess,
                                       ProcessBasicInformation,
                                       &BasicInfo,
                                       sizeof(BasicInfo),
                                       NULL);
    if (!NT_SUCCESS(Status))
        return HRESULT_FROM_NT(Status);

    if (BasicInfo.UniqueProcessId == (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess)
    {
        PK32_WER_REGISTRATION Local;
        HRESULT hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

        RtlAcquirePebLock();
        Local = K32GetWerRegistration(FALSE);
        if (Local)
        {
            *Registration = *Local;
            hr = S_OK;
        }
        RtlReleasePebLock();
        return hr;
    }

#ifdef _WIN64
    /* A WOW64 process keeps its registration in its 32-bit PEB */
    Status = NtQueryInformationProcess(hProcess,
                                       ProcessWow64Information,
                                       &Wow64Peb,
                                       sizeof(Wow64Peb),
                                       NULL);
    if (NT_SUCCESS(Status) && Wow64Peb)
        return HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
#else
    (void)Wow64Peb;
#endif

    Status = NtReadVirtualMemory(hProcess,
                                 &BasicInfo.PebBaseAddress->WerRegistrationData,
                                 &RemoteRegistration,
                                 sizeof(RemoteRegistration),
                                 NULL);
    if (!NT_SUCCESS(Status))
        return HRESULT_FROM_NT(Status);
    if (!RemoteRegistration)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    Status = NtReadVirtualMemory(hProcess,
                                 RemoteRegistration,
                                 Registration,
                                 sizeof(*Registration),
                                 NULL);
    if (!NT_SUCCESS(Status))
        return HRESULT_FROM_NT(Status);
    if (Registration->Size != sizeof(*Registration))
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    Registration->CommandLine[RESTART_MAX_CMD_LINE - 1] = UNICODE_NULL;
    return S_OK;
}

/*
 * @implemented
 */
HRESULT
WINAPI
WerGetFlags(_In_ HANDLE hProcess, _Out_ PDWORD pdwFlags)
{
    K32_WER_REGISTRATION Registration;
    HRESULT hr;

    if (!pdwFlags)
        return E_INVALIDARG;

    hr = K32ReadWerRegistration(hProcess, &Registration);
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
    {
        /* Process defaults apply until the first registration. */
        *pdwFlags = 0;
        return S_OK;
    }
    if (FAILED(hr))
        return hr;

    *pdwFlags = Registration.ReportingFlags;
    return S_OK;
}

/*
 * @implemented
 */
HRESULT
WINAPI
WerSetFlags(_In_ DWORD dwFlags)
{
    PK32_WER_REGISTRATION Registration;

    RtlAcquirePebLock();
    Registration = K32GetWerRegistration(TRUE);
    if (Registration)
        Registration->ReportingFlags = dwFlags;
    RtlReleasePebLock();

    return Registration ? S_OK : E_OUTOFMEMORY;
}

/*
 * @implemented
 */
HRESULT
WINAPI
GetApplicationRecoveryCallback(IN HANDLE hProcess,
                               OUT APPLICATION_RECOVERY_CALLBACK* pRecoveryCallback,
                               OUT PVOID* ppvParameter,
                               PDWORD dwPingInterval,
                               PDWORD dwFlags)
{
    K32_WER_REGISTRATION Registration;
    HRESULT hr;

    if (!pRecoveryCallback)
        return E_INVALIDARG;

    hr = K32ReadWerRegistration(hProcess, &Registration);
    if (FAILED(hr))
        return hr;
    if (!Registration.RecoveryRegistered)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    *pRecoveryCallback = Registration.RecoveryCallback;
    if (ppvParameter)
        *ppvParameter = Registration.RecoveryParameter;
    if (dwPingInterval)
        *dwPingInterval = Registration.PingInterval;
    if (dwFlags)
        *dwFlags = Registration.RecoveryFlags;

    return S_OK;
}


/*
 * @implemented
 */
HRESULT
WINAPI
GetApplicationRestartSettings(IN HANDLE hProcess,
                              OUT PWSTR pwzCommandline  OPTIONAL,
                              IN OUT PDWORD pcchSize,
                              OUT PDWORD pdwFlags  OPTIONAL)
{
    K32_WER_REGISTRATION Registration;
    DWORD Required;
    HRESULT hr;

    if (!pcchSize)
        return E_INVALIDARG;

    hr = K32ReadWerRegistration(hProcess, &Registration);
    if (FAILED(hr))
        return hr;
    if (!Registration.RestartRegistered)
        return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);

    Required = (DWORD)wcslen(Registration.CommandLine) + 1;

    if (!pwzCommandline)
    {
        /* Size query */
        *pcchSize = Required;
        if (pdwFlags)
            *pdwFlags = Registration.RestartFlags;
        return S_OK;
    }

    if (*pcchSize < Required)
    {
        *pcchSize = Required;
        return HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
    }

    RtlCopyMemory(pwzCommandline, Registration.CommandLine, Required * sizeof(WCHAR));
    *pcchSize = Required;
    if (pdwFlags)
        *pdwFlags = Registration.RestartFlags;

    return S_OK;
}


/*
 * @unimplemented
 */
VOID
WINAPI
ApplicationRecoveryFinished(IN BOOL bSuccess)
{
    UNIMPLEMENTED;
}


/*
 * @unimplemented
 */
HRESULT
WINAPI
ApplicationRecoveryInProgress(OUT PBOOL pbCancelled)
{
    UNIMPLEMENTED;
    return E_FAIL;
}


/*
 * @implemented
 */
HRESULT
WINAPI
RegisterApplicationRecoveryCallback(IN APPLICATION_RECOVERY_CALLBACK pRecoveryCallback,
                                    IN PVOID pvParameter  OPTIONAL,
                                    DWORD dwPingInterval,
                                    DWORD dwFlags)
{
    PK32_WER_REGISTRATION Registration;

    if (!pRecoveryCallback || dwPingInterval > RECOVERY_MAX_PING_INTERVAL)
        return E_INVALIDARG;

    if (!dwPingInterval)
        dwPingInterval = RECOVERY_DEFAULT_PING_INTERVAL;

    RtlAcquirePebLock();
    Registration = K32GetWerRegistration(TRUE);
    if (Registration)
    {
        Registration->RecoveryCallback = pRecoveryCallback;
        Registration->RecoveryParameter = pvParameter;
        Registration->PingInterval = dwPingInterval;
        Registration->RecoveryFlags = dwFlags;
        Registration->RecoveryRegistered = TRUE;
    }
    RtlReleasePebLock();

    return Registration ? S_OK : E_OUTOFMEMORY;
}


/*
 * @implemented
 */
HRESULT
WINAPI
UnregisterApplicationRecoveryCallback(VOID)
{
    PK32_WER_REGISTRATION Registration;

    RtlAcquirePebLock();
    Registration = K32GetWerRegistration(FALSE);
    if (Registration)
        Registration->RecoveryRegistered = FALSE;
    RtlReleasePebLock();

    return S_OK;
}


/*
 * @implemented
 */
HRESULT
WINAPI
RegisterApplicationRestart(IN PCWSTR pwzCommandline  OPTIONAL,
                           IN DWORD dwFlags)
{
    PK32_WER_REGISTRATION Registration;
    SIZE_T Length = 0;

    if (dwFlags & ~K32_RESTART_VALID_FLAGS)
        return E_INVALIDARG;

    if (pwzCommandline)
    {
        Length = wcslen(pwzCommandline);
        if (Length >= RESTART_MAX_CMD_LINE)
            return E_INVALIDARG;
    }

    RtlAcquirePebLock();
    Registration = K32GetWerRegistration(TRUE);
    if (Registration)
    {
        if (Length)
            RtlCopyMemory(Registration->CommandLine, pwzCommandline, Length * sizeof(WCHAR));
        Registration->CommandLine[Length] = UNICODE_NULL;
        Registration->RestartFlags = dwFlags;
        Registration->RestartRegistered = TRUE;
    }
    RtlReleasePebLock();

    return Registration ? S_OK : E_OUTOFMEMORY;
}


/*
 * @implemented
 */
HRESULT
WINAPI
UnregisterApplicationRestart(VOID)
{
    PK32_WER_REGISTRATION Registration;

    RtlAcquirePebLock();
    Registration = K32GetWerRegistration(FALSE);
    if (Registration)
        Registration->RestartRegistered = FALSE;
    RtlReleasePebLock();

    return S_OK;
}


/*
 * @implemented
 */
BOOLEAN
WINAPI
CreateSymbolicLinkW(IN LPCWSTR lpSymlinkFileName,
                    IN LPCWSTR lpTargetFileName,
                    IN DWORD dwFlags)
{
    IO_STATUS_BLOCK IoStatusBlock;
    OBJECT_ATTRIBUTES ObjectAttributes;
    HANDLE hSymlink = NULL;
    UNICODE_STRING SymlinkFileName = { 0, 0, NULL };
    UNICODE_STRING TargetFileName = { 0, 0, NULL };
    BOOLEAN bAllocatedTarget = FALSE, bRelativePath = FALSE;
    LPWSTR lpTargetFullFileName = NULL;
    SIZE_T cbPrintName;
    SIZE_T cbReparseData;
    PREPARSE_DATA_BUFFER pReparseData = NULL;
    PBYTE pBufTail;
    NTSTATUS Status;
    ULONG dwCreateOptions;
    DWORD dwErr;

    if(!lpSymlinkFileName || !lpTargetFileName || (dwFlags | SYMBOLIC_LINK_FLAG_DIRECTORY) != SYMBOLIC_LINK_FLAG_DIRECTORY)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if(dwFlags & SYMBOLIC_LINK_FLAG_DIRECTORY)
        dwCreateOptions = FILE_DIRECTORY_FILE;
    else
        dwCreateOptions = FILE_NON_DIRECTORY_FILE;

    switch(RtlDetermineDosPathNameType_U(lpTargetFileName))
    {
    case RtlPathTypeUnknown:
    case RtlPathTypeRooted:
    case RtlPathTypeRelative:
        bRelativePath = TRUE;
        RtlInitUnicodeString(&TargetFileName, lpTargetFileName);
        break;

    case RtlPathTypeDriveRelative:
        {
            LPWSTR FilePart;
            SIZE_T cchTargetFullFileName;

            cchTargetFullFileName = GetFullPathNameW(lpTargetFileName, 0, NULL, &FilePart);

            if(cchTargetFullFileName == 0)
            {
                dwErr = GetLastError();
                goto Cleanup;
            }

            lpTargetFullFileName = RtlAllocateHeap(RtlGetProcessHeap(), 0, cchTargetFullFileName * sizeof(WCHAR));

            if(lpTargetFullFileName == NULL)
            {
                dwErr = ERROR_NOT_ENOUGH_MEMORY;
                goto Cleanup;
            }

            if(GetFullPathNameW(lpTargetFileName, cchTargetFullFileName, lpTargetFullFileName, &FilePart) == 0)
            {
                dwErr = GetLastError();
                goto Cleanup;
            }
        }

        lpTargetFileName = lpTargetFullFileName;

        // fallthrough

    case RtlPathTypeUncAbsolute:
    case RtlPathTypeDriveAbsolute:
    case RtlPathTypeLocalDevice:
    case RtlPathTypeRootLocalDevice:
    default:
        if(!RtlDosPathNameToNtPathName_U(lpTargetFileName, &TargetFileName, NULL, NULL))
        {
            bAllocatedTarget = TRUE;
            dwErr = ERROR_INVALID_PARAMETER;
            goto Cleanup;
        }
    }

    cbPrintName = wcslen(lpTargetFileName) * sizeof(WCHAR);
    cbReparseData = FIELD_OFFSET(REPARSE_DATA_BUFFER, SymbolicLinkReparseBuffer.PathBuffer) + TargetFileName.Length + cbPrintName;
    pReparseData = RtlAllocateHeap(RtlGetProcessHeap(), 0, cbReparseData);

    if(pReparseData == NULL)
    {
        dwErr = ERROR_NOT_ENOUGH_MEMORY;
        goto Cleanup;
    }

    pBufTail = (PBYTE)(pReparseData->SymbolicLinkReparseBuffer.PathBuffer);

    pReparseData->ReparseTag = (ULONG)IO_REPARSE_TAG_SYMLINK;
    pReparseData->ReparseDataLength = (USHORT)cbReparseData - REPARSE_DATA_BUFFER_HEADER_SIZE;
    pReparseData->Reserved = 0;

    pReparseData->SymbolicLinkReparseBuffer.SubstituteNameOffset = 0;
    pReparseData->SymbolicLinkReparseBuffer.SubstituteNameLength = TargetFileName.Length;
    pBufTail += pReparseData->SymbolicLinkReparseBuffer.SubstituteNameOffset;
    RtlCopyMemory(pBufTail, TargetFileName.Buffer, TargetFileName.Length);

    pReparseData->SymbolicLinkReparseBuffer.PrintNameOffset = pReparseData->SymbolicLinkReparseBuffer.SubstituteNameLength;
    pReparseData->SymbolicLinkReparseBuffer.PrintNameLength = (USHORT)cbPrintName;
    pBufTail += pReparseData->SymbolicLinkReparseBuffer.PrintNameOffset;
    RtlCopyMemory(pBufTail, lpTargetFileName, cbPrintName);

    pReparseData->SymbolicLinkReparseBuffer.Flags = 0;

    if(bRelativePath)
        pReparseData->SymbolicLinkReparseBuffer.Flags |= 1; // TODO! give this lone flag a name

    if(!RtlDosPathNameToNtPathName_U(lpSymlinkFileName, &SymlinkFileName, NULL, NULL))
    {
        dwErr = ERROR_PATH_NOT_FOUND;
        goto Cleanup;
    }

    InitializeObjectAttributes(&ObjectAttributes, &SymlinkFileName, OBJ_CASE_INSENSITIVE, NULL, NULL);

    Status = NtCreateFile
    (
        &hSymlink,
        FILE_WRITE_ATTRIBUTES | DELETE | SYNCHRONIZE,
        &ObjectAttributes,
        &IoStatusBlock,
        NULL,
        FILE_ATTRIBUTE_NORMAL,
        0,
        FILE_CREATE,
        FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT | dwCreateOptions,
        NULL,
        0
    );

    if(!NT_SUCCESS(Status))
    {
        dwErr = RtlNtStatusToDosError(Status);
        goto Cleanup;
    }

    Status = NtFsControlFile
    (
        hSymlink,
        NULL,
        NULL,
        NULL,
        &IoStatusBlock,
        FSCTL_SET_REPARSE_POINT,
        pReparseData,
        cbReparseData,
        NULL,
        0
    );

    if(!NT_SUCCESS(Status))
    {
        FILE_DISPOSITION_INFORMATION DispInfo;
        DispInfo.DeleteFile = TRUE;
        NtSetInformationFile(hSymlink, &IoStatusBlock, &DispInfo, sizeof(DispInfo), FileDispositionInformation);

        dwErr = RtlNtStatusToDosError(Status);
        goto Cleanup;
    }

    dwErr = NO_ERROR;

Cleanup:
    if(hSymlink)
        NtClose(hSymlink);

    RtlFreeUnicodeString(&SymlinkFileName);
    if (bAllocatedTarget)
    {
        RtlFreeHeap(RtlGetProcessHeap(),
                    0,
                    TargetFileName.Buffer);
    }

    if(lpTargetFullFileName)
        RtlFreeHeap(RtlGetProcessHeap(), 0, lpTargetFullFileName);

    if(pReparseData)
        RtlFreeHeap(RtlGetProcessHeap(), 0, pReparseData);

    if(dwErr)
    {
        SetLastError(dwErr);
        return FALSE;
    }

    return TRUE;
}


/*
 * @implemented
 */
BOOLEAN
NTAPI
CreateSymbolicLinkA(IN LPCSTR lpSymlinkFileName,
                    IN LPCSTR lpTargetFileName,
                    IN DWORD dwFlags)
{
    PWCHAR SymlinkW, TargetW;
    BOOLEAN Ret;

    if(!lpSymlinkFileName || !lpTargetFileName)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!(SymlinkW = FilenameA2W(lpSymlinkFileName, FALSE)))
        return FALSE;

    if (!(TargetW = FilenameA2W(lpTargetFileName, TRUE)))
        return FALSE;

    Ret = CreateSymbolicLinkW(SymlinkW,
                              TargetW,
                              dwFlags);

    RtlFreeHeap(RtlGetProcessHeap(), 0, SymlinkW);
    RtlFreeHeap(RtlGetProcessHeap(), 0, TargetW);

    return Ret;
}


/*
 * @implemented
 */
DWORD
WINAPI
GetFinalPathNameByHandleA(IN HANDLE hFile,
                          OUT LPSTR lpszFilePath,
                          IN DWORD cchFilePath,
                          IN DWORD dwFlags)
{
    WCHAR FilePathW[MAX_PATH], *Buffer = FilePathW;
    UNICODE_STRING FilePathU;
    ANSI_STRING FilePathA;
    DWORD Capacity = RTL_NUMBER_OF(FilePathW);
    DWORD PreviousError = GetLastError();
    DWORD Ret, Required;
    NTSTATUS Status;

    /* Query into our own buffer: the ANSI byte count need not equal the
     * caller's capacity in WCHARs, including for a size-only query. */
    for (;;)
    {
        Ret = GetFinalPathNameByHandleW(hFile, Buffer, Capacity, dwFlags);
        if (Ret == 0)
            goto Cleanup;
        if (Ret < Capacity)
            break;
        if (Buffer != FilePathW)
            RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
        Buffer = NULL;
        if (Ret >= MAXUSHORT / sizeof(WCHAR))
        {
            SetLastError(ERROR_FILENAME_EXCED_RANGE);
            Ret = 0;
            goto Cleanup;
        }
        Capacity = Ret + 1;
        Buffer = RtlAllocateHeap(RtlGetProcessHeap(), 0, Capacity * sizeof(WCHAR));
        if (!Buffer)
        {
            SetLastError(ERROR_NOT_ENOUGH_MEMORY);
            Ret = 0;
            goto Cleanup;
        }
    }
    FilePathU.Buffer = Buffer;
    FilePathU.Length = (USHORT)(Ret * sizeof(WCHAR));
    FilePathU.MaximumLength = (USHORT)(FilePathU.Length + sizeof(WCHAR));
    Required = AreFileApisANSI() ? RtlUnicodeStringToAnsiSize(&FilePathU) :
                                   RtlUnicodeStringToOemSize(&FilePathU);
    Ret = Required - 1;
    /* Windows' ANSI size probes also exclude the terminator, unlike W. */
    if (lpszFilePath && cchFilePath >= Required)
    {
        FilePathA.Buffer = lpszFilePath;
        FilePathA.Length = 0;
        FilePathA.MaximumLength = (USHORT)min(cchFilePath, MAXUSHORT);
        Status = AreFileApisANSI() ? RtlUnicodeStringToAnsiString(&FilePathA, &FilePathU, FALSE) :
                                     RtlUnicodeStringToOemString(&FilePathA, &FilePathU, FALSE);
        if (!NT_SUCCESS(Status))
        {
            BaseSetLastNTError(Status);
            Ret = 0;
            goto Cleanup;
        }
        Ret = FilePathA.Length;
    }
    SetLastError(PreviousError);
Cleanup:
    if (Buffer && Buffer != FilePathW)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Buffer);
    return Ret;
}


/*
 * @unimplemented
 */
BOOL
WINAPI
SetFileBandwidthReservation(IN HANDLE hFile,
                            IN DWORD nPeriodMilliseconds,
                            IN DWORD nBytesPerPeriod,
                            IN BOOL bDiscardable,
                            OUT LPDWORD lpTransferSize,
                            OUT LPDWORD lpNumOutstandingRequests)
{
    UNIMPLEMENTED;
    return FALSE;
}


/*
 * @unimplemented
 */
BOOL
WINAPI
GetFileBandwidthReservation(IN HANDLE hFile,
                            OUT LPDWORD lpPeriodMilliseconds,
                            OUT LPDWORD lpBytesPerPeriod,
                            OUT LPBOOL pDiscardable,
                            OUT LPDWORD lpTransferSize,
                            OUT LPDWORD lpNumOutstandingRequests)
{
    UNIMPLEMENTED;
    return FALSE;
}


/*
 * @implemented
 */
HANDLE
WINAPI
OpenFileById(IN HANDLE hFile,
             IN LPFILE_ID_DESCRIPTOR lpFileID,
             IN DWORD dwDesiredAccess,
             IN DWORD dwShareMode,
             IN LPSECURITY_ATTRIBUTES lpSecurityAttributes  OPTIONAL,
             IN DWORD dwFlags)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatusBlock;
    UNICODE_STRING Name;
    HANDLE File;
    ULONG Options = FILE_OPEN_BY_FILE_ID;
    NTSTATUS Status;

    if (!lpFileID || lpFileID->dwSize != sizeof(*lpFileID) ||
        (unsigned)lpFileID->Type >= MaximumFileIdType)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return INVALID_HANDLE_VALUE;
    }

    Name.Buffer = (PWSTR)&lpFileID->FileId;
    Name.Length = Name.MaximumLength = (lpFileID->Type == FileIdType) ?
                                      sizeof(lpFileID->FileId) : sizeof(lpFileID->ObjectId);
    if (!(dwFlags & FILE_FLAG_OVERLAPPED))
        Options |= FILE_SYNCHRONOUS_IO_NONALERT;
    if (dwFlags & FILE_FLAG_WRITE_THROUGH)
        Options |= FILE_WRITE_THROUGH;
    if (dwFlags & FILE_FLAG_NO_BUFFERING)
        Options |= FILE_NO_INTERMEDIATE_BUFFERING;
    if (dwFlags & FILE_FLAG_RANDOM_ACCESS)
        Options |= FILE_RANDOM_ACCESS;
    if (dwFlags & FILE_FLAG_SEQUENTIAL_SCAN)
        Options |= FILE_SEQUENTIAL_ONLY;
    if (dwFlags & FILE_FLAG_BACKUP_SEMANTICS)
        Options |= FILE_OPEN_FOR_BACKUP_INTENT;
    if (dwFlags & FILE_FLAG_OPEN_REPARSE_POINT)
        Options |= FILE_OPEN_REPARSE_POINT;
    if (dwFlags & FILE_FLAG_OPEN_NO_RECALL)
        Options |= FILE_OPEN_NO_RECALL;
    if (dwFlags & FILE_FLAG_DELETE_ON_CLOSE)
    {
        Options |= FILE_DELETE_ON_CLOSE;
        dwDesiredAccess |= DELETE;
    }

    InitializeObjectAttributes(&ObjectAttributes, &Name,
                               OBJ_CASE_INSENSITIVE, hFile, NULL);
    if (lpSecurityAttributes)
    {
        if (lpSecurityAttributes->bInheritHandle)
            ObjectAttributes.Attributes |= OBJ_INHERIT;
        ObjectAttributes.SecurityDescriptor = lpSecurityAttributes->lpSecurityDescriptor;
    }

    Status = NtCreateFile(&File,
                          dwDesiredAccess | SYNCHRONIZE | FILE_READ_ATTRIBUTES,
                          &ObjectAttributes, &IoStatusBlock, NULL, 0,
                          dwShareMode, FILE_OPEN, Options, NULL, 0);
    if (!NT_SUCCESS(Status))
    {
        BaseSetLastNTError(Status);
        return INVALID_HANDLE_VALUE;
    }
    return File;
}



/*
  Vista+ MUI support functions

  References:
   Evolution of MUI Support across Windows Versions: https://learn.microsoft.com/en-us/windows/win32/intl/evolution-of-mui-support-across-windows-versions
   Comparing Windows XP Professional Multilingual Options: https://learn.microsoft.com/en-us/previous-versions/windows/it-pro/windows-xp/bb457045(v=technet.10)?redirectedfrom=MSDN

  More info:
   https://web.archive.org/web/20170930153551/http://msdn.microsoft.com/en-us/goglobal/bb978454.aspx
   https://learn.microsoft.com/en-us/windows/win32/intl/multilingual-user-interface-functions
*/

/* FUNCTIONS *****************************************************************/


#define MUI_SIGNATURE 0xfecdfecd
struct mui_resource
{
    DWORD signature;
    DWORD size;
    DWORD version;
    DWORD path_type;
    DWORD file_type;
    DWORD system_attributes;
    DWORD fallback_location;
    BYTE service_checksum[16];
    BYTE checksum[16];
    DWORD unk1[2];
    DWORD mui_path_off;
    DWORD mui_path_size;
    DWORD unk2[2];
    DWORD ln_type_name_off;
    DWORD ln_type_name_size;
    DWORD ln_type_id_off;
    DWORD ln_type_id_size;
    DWORD mui_type_name_off;
    DWORD mui_type_name_size;
    DWORD mui_type_id_off;
    DWORD mui_type_id_size;
    DWORD lang_off;
    DWORD lang_size;
    DWORD fallback_lang_off;
    DWORD fallback_lang_size;
};


static BOOL validate_mui_resource(struct mui_resource *mui, DWORD size)
{
    if (size >= sizeof(DWORD) && mui->signature != MUI_SIGNATURE)
    {
        SetLastError(ERROR_MUI_INVALID_RC_CONFIG);
        return FALSE;
    }

    size = min( size, mui->size );
    if (size < sizeof(*mui) ||
        mui->ln_type_name_off >= size || mui->ln_type_name_size > size - mui->ln_type_name_off ||
        mui->ln_type_id_off >= size || mui->ln_type_id_size > size - mui->ln_type_id_off ||
        mui->mui_type_name_off >= size || mui->mui_type_name_size > size - mui->mui_type_name_off ||
        mui->mui_type_id_off >= size || mui->mui_type_id_size > size - mui->mui_type_id_off ||
        mui->lang_off >= size || mui->lang_size > size - mui->lang_off ||
        mui->fallback_lang_off >= size || mui->fallback_lang_size > size - mui->fallback_lang_off)
    {
        SetLastError(ERROR_BAD_EXE_FORMAT);
        return FALSE;
    }
    return TRUE;
}


/******************************************************************************
 *	GetFileMUIInfo   (kernelbase.@)
 */
BOOL WINAPI DECLSPEC_HOTPATCH GetFileMUIInfo( DWORD flags, const WCHAR *path,
                                              FILEMUIINFO *info, DWORD *size )
{
    DWORD off, mui_size, type = MUI_FILETYPE_NOT_LANGUAGE_NEUTRAL;
    struct mui_resource *mui = NULL;
    HMODULE hmod;
    HRSRC hrsrc;

    DPRINT("%lu, %S, %p, %p\n", flags, path, info, size);

    if (!path || !size || (*size && !info) ||
            (info && (*size < sizeof(*info) || info->dwSize != *size ||
                      info->dwVersion != MUI_FILEINFO_VERSION)))
    {
        if (size) *size = 0;
        SetLastError( ERROR_INVALID_PARAMETER );
        return FALSE;
    }

    if (!flags) flags = MUI_QUERY_TYPE | MUI_QUERY_CHECKSUM;

    hmod = LoadLibraryExW( path, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE );
    if (!hmod) return FALSE;

    hrsrc = FindResourceW( hmod, (LPCWSTR)(ULONG_PTR)1, L"MUI" );
    if (hrsrc)
    {
        mui = LockResource( LoadResource(hmod, hrsrc) );
        if (mui) mui_size = SizeofResource( hmod, hrsrc );
        if (!mui || !validate_mui_resource( mui, mui_size ))
        {
            FreeLibrary( hmod );
            return FALSE;
        }
        if (mui->file_type & (MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN >> 1))
            type = MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN;
        else if (mui->file_type & (MUI_FILETYPE_LANGUAGE_NEUTRAL_MUI >> 1))
            type = MUI_FILETYPE_LANGUAGE_NEUTRAL_MUI;
    }
    if (type == MUI_FILETYPE_NOT_LANGUAGE_NEUTRAL)
    {
        FreeLibrary( hmod );

        if (!info)
        {
            *size = sizeof(*info);
            return TRUE;
        }
        if (info->dwSize < sizeof(*info))
        {
            SetLastError( ERROR_INSUFFICIENT_BUFFER );
            return FALSE;
        }

        memset( info, 0, sizeof(*info) );
        info->dwSize = *size;
        info->dwVersion = MUI_FILEINFO_VERSION;
        if (flags & MUI_QUERY_TYPE) info->dwFileType = type;
        return TRUE;
    }

    off = offsetof(FILEMUIINFO, abBuffer);
    if (flags & MUI_QUERY_LANGUAGE_NAME)
    {
        off += type == MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN ?
            mui->fallback_lang_size : mui->lang_size;
    }
    if (flags & MUI_QUERY_RESOURCE_TYPES)
    {
        if (type == MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN)
            off += mui->ln_type_name_size + mui->ln_type_id_size;
        off += mui->mui_type_name_size + mui->mui_type_id_size;
    }
    if (off < sizeof(*info)) off = sizeof(*info);

    if (!info || info->dwSize < off)
    {
        FreeLibrary( hmod );
        *size = off;
        SetLastError( ERROR_INSUFFICIENT_BUFFER );
        return FALSE;
    }

    off = 0;
    memset( info, 0, sizeof(*info) );
    info->dwSize = *size;
    info->dwVersion = MUI_FILEINFO_VERSION;
    if (flags & MUI_QUERY_TYPE) info->dwFileType = type;
    if (flags & MUI_QUERY_CHECKSUM)
    {
        memcpy( info->pChecksum, mui->checksum, sizeof(info->pChecksum) );
        memcpy( info->pServiceChecksum, mui->service_checksum, sizeof(info->pServiceChecksum) );
    }
    if (flags & MUI_QUERY_LANGUAGE_NAME)
    {
        if (type == MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN && mui->fallback_lang_off)
        {
            info->dwLanguageNameOffset = offsetof(FILEMUIINFO, abBuffer);
            memcpy(info->abBuffer, ((BYTE *)mui) + mui->fallback_lang_off,
                    mui->fallback_lang_size);
            off += mui->fallback_lang_size;
        }
        if (type == MUI_FILETYPE_LANGUAGE_NEUTRAL_MUI && mui->lang_off)
        {
            info->dwLanguageNameOffset = offsetof(FILEMUIINFO, abBuffer);
            memcpy(info->abBuffer, ((BYTE *)mui) + mui->lang_off, mui->lang_size);
            off += mui->lang_size;
        }
    }
    if (flags & MUI_QUERY_RESOURCE_TYPES && type & MUI_FILETYPE_LANGUAGE_NEUTRAL_MAIN)
    {
        if (mui->ln_type_id_size && mui->ln_type_id_off)
        {
            info->dwTypeIDMainSize = mui->ln_type_id_size / sizeof(DWORD);
            info->dwTypeIDMainOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->ln_type_id_off, mui->ln_type_id_size);
            off += mui->ln_type_id_size;
        }
        if (mui->ln_type_name_off)
        {
            info->dwTypeNameMainOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->ln_type_name_off, mui->ln_type_name_size);
            off += mui->ln_type_name_size;
        }
        if (mui->mui_type_id_size && mui->mui_type_id_off)
        {
            info->dwTypeIDMUISize = mui->mui_type_id_size / sizeof(DWORD);
            info->dwTypeIDMUIOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->mui_type_id_off, mui->mui_type_id_size);
            off += mui->mui_type_id_size;
        }
        if (mui->mui_type_name_off)
        {
            info->dwTypeNameMUIOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->mui_type_name_off, mui->mui_type_name_size);
            off += mui->mui_type_name_size;
        }
    }
    else if(flags & MUI_QUERY_RESOURCE_TYPES)
    {
        if (mui->ln_type_id_size && mui->ln_type_id_off)
        {
            info->dwTypeIDMUISize = mui->ln_type_id_size / sizeof(DWORD);
            info->dwTypeIDMUIOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->ln_type_id_off, mui->ln_type_id_size);
            off += mui->ln_type_id_size;
        }
        if (mui->ln_type_name_off)
        {
            info->dwTypeNameMUIOffset = offsetof(FILEMUIINFO, abBuffer[off]);
            memcpy(info->abBuffer + off, ((BYTE *)mui) + mui->ln_type_name_off, mui->ln_type_name_size);
            off += mui->ln_type_name_size;
        }
    }

    FreeLibrary( hmod );
    return TRUE;
}

/*
 * @unimplemented
 */
BOOL
WINAPI
GetFileMUIPath(
    DWORD dwFlags,
    PCWSTR pcwszFilePath,
    PWSTR pwszLanguage,
    PULONG pcchLanguage,
    PWSTR pwszFileMUIPath,
    PULONG pcchFileMUIPath,
    PULONGLONG pululEnumerator)
{
    DPRINT1("%x %p %p %p %p %p\n", dwFlags, pcwszFilePath, pwszLanguage, pwszFileMUIPath, pcchFileMUIPath, pululEnumerator);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/*
 * @unimplemented
 */
#if 0 // This is Windows 7+
BOOL
WINAPI
GetProcessPreferredUILanguages(
    DWORD dwFlags,
    PULONG pulNumLanguages,
    PZZWSTR pwszLanguagesBuffer,
    PULONG pcchLanguagesBuffer)
{
    DPRINT1("%x %p %p %p\n", dwFlags, pulNumLanguages, pwszLanguagesBuffer, pcchLanguagesBuffer);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
#endif

/*
 * Synthesize a single-language double-null-terminated multi-string
 * ("en-US\0\0" for MUI_LANGUAGE_NAME, "0409\0\0" for MUI_LANGUAGE_ID).
 * Returns the MSDN-documented (count, char-length, optional buffer) triple
 * and honours the two-phase (probe → full) calling convention used by
 * Qt6, MSI, .NET, modern Win7+ installers.
 */
static BOOL
SynthesizeSingleLangList(
    DWORD dwFlags,
    DWORD dwAllowedFlags,
    BOOL bDefaultToLanguageId,
    PULONG pulNumLanguages,
    PZZWSTR pwszLanguagesBuffer,
    PULONG pcchLanguagesBuffer)
{
    /* Layout: language string + extra terminating null. */
    static const WCHAR langName[] = { 'e','n','-','U','S',0,0 }; /* 7 WCHAR */
    static const WCHAR langId[]   = { '0','4','0','9',0,0 };     /* 6 WCHAR */
    const WCHAR *src;
    ULONG srcLen;

    if ((dwFlags & ~dwAllowedFlags) ||
        ((dwFlags & MUI_LANGUAGE_ID) && (dwFlags & MUI_LANGUAGE_NAME)))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if (!pulNumLanguages || !pcchLanguagesBuffer)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    if ((dwFlags & MUI_LANGUAGE_ID) ||
        (!(dwFlags & MUI_LANGUAGE_NAME) && bDefaultToLanguageId))
    {
        src = langId;
        srcLen = ARRAYSIZE(langId);
    }
    else
    {
        src = langName;
        srcLen = ARRAYSIZE(langName);
    }

    *pulNumLanguages = 1;

    if (pwszLanguagesBuffer == NULL)
    {
        if (*pcchLanguagesBuffer != 0)
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        /* Probe call: report required size without writing. */
        *pcchLanguagesBuffer = srcLen;
        return TRUE;
    }

    if (*pcchLanguagesBuffer < srcLen)
    {
        *pcchLanguagesBuffer = srcLen;
        SetLastError(ERROR_INSUFFICIENT_BUFFER);
        return FALSE;
    }

    RtlCopyMemory(pwszLanguagesBuffer, src, srcLen * sizeof(WCHAR));
    *pcchLanguagesBuffer = srcLen;
    return TRUE;
}

BOOL
WINAPI
GetSystemPreferredUILanguages(
    DWORD dwFlags,
    PULONG pulNumLanguages,
    PZZWSTR pwszLanguagesBuffer,
    PULONG pcchLanguagesBuffer)
{
    return SynthesizeSingleLangList(dwFlags,
                                    MUI_LANGUAGE_NAME | MUI_LANGUAGE_ID | MUI_MACHINE_LANGUAGE_SETTINGS,
                                    FALSE,
                                    pulNumLanguages,
                                    pwszLanguagesBuffer,
                                    pcchLanguagesBuffer);
}

BOOL
WINAPI
GetThreadPreferredUILanguages(
    DWORD dwFlags,
    PULONG pulNumLanguages,
    PZZWSTR pwszLanguagesBuffer,
    PULONG pcchLanguagesBuffer)
{
    return SynthesizeSingleLangList(dwFlags,
                                    MUI_LANGUAGE_NAME | MUI_LANGUAGE_ID | MUI_UI_FALLBACK,
                                    TRUE,
                                    pulNumLanguages,
                                    pwszLanguagesBuffer,
                                    pcchLanguagesBuffer);
}

/*
 * @unimplemented
 */
LANGID
WINAPI
GetThreadUILanguage(VOID)
{
    return LANGIDFROMLCID(NtCurrentTeb()->CurrentLocale);
}

/*
 * @unimplemented
 */
BOOL
WINAPI
GetUILanguageInfo(
    DWORD dwFlags,
    PCZZWSTR pwmszLanguage,
    PZZWSTR pwszFallbackLanguages,
    PDWORD pcchFallbackLanguages,
    PDWORD pdwAttributes)
{
    DPRINT1("%x %p %p %p %p\n", dwFlags, pwmszLanguage, pwszFallbackLanguages, pcchFallbackLanguages, pdwAttributes);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}


BOOL
WINAPI
GetUserPreferredUILanguages(
    DWORD dwFlags,
    PULONG pulNumLanguages,
    PZZWSTR pwszLanguagesBuffer,
    PULONG pcchLanguagesBuffer)
{
    return SynthesizeSingleLangList(dwFlags,
                                    MUI_LANGUAGE_NAME | MUI_LANGUAGE_ID,
                                    FALSE,
                                    pulNumLanguages,
                                    pwszLanguagesBuffer,
                                    pcchLanguagesBuffer);
}

/*
 * @unimplemented
 */
#if 0 // Tis is Windows 7+
BOOL
WINAPI
SetProcessPreferredUILanguages(
    DWORD dwFlags,
    PCZZWSTR pwszLanguagesBuffer,
    PULONG pulNumLanguages)
{
    DPRINT1("%x %p %p\n", dwFlags, pwszLanguagesBuffer, pulNumLanguages);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
#endif

/*
 * @unimplemented
 */
BOOL
WINAPI
SetThreadPreferredUILanguages(
    DWORD dwFlags,
    PCZZWSTR pwszLanguagesBuffer,
    PULONG pulNumLanguages
    )
{
    DPRINT1("%x %p %p\n", dwFlags, pwszLanguagesBuffer, pulNumLanguages);
    SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}

/******************************************************************************
 *           CompareStringOrdinal    (KERNEL32.@)
 */
INT WINAPI CompareStringOrdinal(const WCHAR *str1, INT len1, const WCHAR *str2, INT len2, BOOL ignore_case)
{
    int ret;

    if (!str1 || !str2)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (len1 < 0) len1 = strlenW(str1);
    if (len2 < 0) len2 = strlenW(str2);
    ret = RtlCompareUnicodeStrings( str1, len1, str2, len2, ignore_case );
    if (ret < 0) return CSTR_LESS_THAN;
    if (ret > 0) return CSTR_GREATER_THAN;
    return CSTR_EQUAL;
}

/******************************************************************************
 *           FindStringOrdinal    (KERNEL32.@)
 */
INT WINAPI FindStringOrdinal(DWORD flag, const WCHAR *src, INT src_size,
                             const WCHAR *val, INT val_size, BOOL ignore_case)
{
    INT offset, inc, count;

    if (!src || !val)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return -1;
    }

    if (flag != FIND_FROMSTART && flag != FIND_FROMEND &&
        flag != FIND_STARTSWITH && flag != FIND_ENDSWITH)
    {
        SetLastError(ERROR_INVALID_FLAGS);
        return -1;
    }

    if (src_size == -1) src_size = strlenW(src);
    if (val_size == -1) val_size = strlenW(val);

    SetLastError(ERROR_SUCCESS);
    src_size -= val_size;
    if (src_size < 0) return -1;

    /* FROMSTART/FROMEND scan every position, STARTSWITH/ENDSWITH only one */
    count = (flag & (FIND_FROMSTART | FIND_FROMEND)) ? src_size + 1 : 1;
    offset = (flag & (FIND_FROMSTART | FIND_STARTSWITH)) ? 0 : src_size;
    inc = (flag & (FIND_FROMSTART | FIND_STARTSWITH)) ? 1 : -1;
    while (count--)
    {
        if (CompareStringOrdinal(src + offset, val_size, val, val_size, ignore_case) == CSTR_EQUAL)
            return offset;
        offset += inc;
    }
    return -1;
}
