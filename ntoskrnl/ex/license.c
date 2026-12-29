/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Product policy (license value) queries
 * COPYRIGHT:   Copyright 2026 Justin Miller <justin.miller@reactos.org>
 */

/* INCLUDES *******************************************************************/

#include <ntoskrnl.h>

/* GLOBALS ********************************************************************/

/* ReactOS loads no product policy, these are the values programs rely on */
static const UNICODE_STRING ExpMuiLanguageName = RTL_CONSTANT_STRING(L"Kernel-MUI-Language-Allowed");
static const UNICODE_STRING ExpMuiNumberName = RTL_CONSTANT_STRING(L"Kernel-MUI-Number-Allowed");
static const WCHAR ExpMuiLanguageValue[] = L"EMPTY";
static const ULONG ExpMuiNumberValue = 1;

/* PUBLIC FUNCTIONS ***********************************************************/

/**
 * @brief
 * Reads a named value from the product policy.
 *
 * @param[in] ValueName
 * The name of the policy value.
 *
 * @param[out] Type
 * Optionally receives the registry type of the value.
 *
 * @param[out] Data
 * Optionally receives the value data.
 *
 * @param[in] DataSize
 * The size of @p Data, in bytes.
 *
 * @param[out] ResultDataSize
 * Receives the size of the value data.
 *
 * @return
 * STATUS_SUCCESS, STATUS_INVALID_PARAMETER for a missing name or output size,
 * STATUS_OBJECT_NAME_NOT_FOUND for an unknown value, or STATUS_BUFFER_TOO_SMALL.
 */
NTSTATUS
NTAPI
NtQueryLicenseValue(
    _In_ PCUNICODE_STRING ValueName,
    _Out_opt_ PULONG Type,
    _Out_writes_bytes_to_opt_(DataSize, *ResultDataSize) PVOID Data,
    _In_ ULONG DataSize,
    _Out_ PULONG ResultDataSize)
{
    KPROCESSOR_MODE PreviousMode = ExGetPreviousMode();
    UNICODE_STRING CapturedName;
    const VOID *Value;
    ULONG ValueType, ValueSize;
    NTSTATUS Status;

    PAGED_CODE();

    if ((ValueName == NULL) || (ResultDataSize == NULL))
        return STATUS_INVALID_PARAMETER;

    if (PreviousMode != KernelMode)
    {
        _SEH2_TRY
        {
            ProbeForWriteUlong(ResultDataSize);
            if (Type)
                ProbeForWriteUlong(Type);
            if (Data)
                ProbeForWrite(Data, DataSize, sizeof(UCHAR));
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return _SEH2_GetExceptionCode());
        }
        _SEH2_END;
    }

    Status = ProbeAndCaptureUnicodeString(&CapturedName, PreviousMode, ValueName);
    if (!NT_SUCCESS(Status))
        return Status;

    if ((CapturedName.Buffer == NULL) || (CapturedName.Length < sizeof(WCHAR)))
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if (RtlEqualUnicodeString(&CapturedName, &ExpMuiLanguageName, TRUE))
    {
        Value = ExpMuiLanguageValue;
        ValueSize = sizeof(ExpMuiLanguageValue);
        ValueType = REG_SZ;
    }
    else if (RtlEqualUnicodeString(&CapturedName, &ExpMuiNumberName, TRUE))
    {
        Value = &ExpMuiNumberValue;
        ValueSize = sizeof(ExpMuiNumberValue);
        ValueType = REG_DWORD;
    }
    else
    {
        Status = STATUS_OBJECT_NAME_NOT_FOUND;
    }

    ReleaseCapturedUnicodeString(&CapturedName, PreviousMode);
    if (!NT_SUCCESS(Status))
        return Status;

    _SEH2_TRY
    {
        if (Type)
            *Type = ValueType;
        *ResultDataSize = ValueSize;

        if (DataSize < ValueSize)
            Status = STATUS_BUFFER_TOO_SMALL;
        else if (!Data)
            Status = STATUS_INVALID_PARAMETER;
        else
            RtlCopyMemory(Data, Value, ValueSize);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

    return Status;
}

/* EOF */
