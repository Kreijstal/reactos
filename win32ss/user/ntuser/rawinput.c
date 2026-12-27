/*
 * PROJECT:     ReactOS Win32k subsystem
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Functions related to Raw Input handling
 * COPYRIGHT:   Copyright 2026 Hervé Poussineau
 */

#include <win32k.h>
#define NDEBUG
#include <debug.h>

#ifndef HID_USAGE_PAGE_GENERIC
#define HID_USAGE_PAGE_GENERIC      0x01
#endif

#ifndef HID_USAGE_GENERIC_MOUSE
#define HID_USAGE_GENERIC_MOUSE     0x02
#endif

#ifndef HID_USAGE_GENERIC_KEYBOARD
#define HID_USAGE_GENERIC_KEYBOARD  0x06
#endif

typedef struct _USER_RAWINPUT
{
    LIST_ENTRY ListEntry;
    HRAWINPUT hRawInput;
    RAWINPUT RawInput;
} USER_RAWINPUT, *PUSER_RAWINPUT;

C_ASSERT(FIELD_OFFSET(RAWINPUT, data) == sizeof(RAWINPUTHEADER));
C_ASSERT(sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) <= sizeof(RAWINPUT));
C_ASSERT(sizeof(RAWINPUTHEADER) + sizeof(RAWKEYBOARD) <= sizeof(RAWINPUT));

#define MAX_RAWINPUT_PER_QUEUE 256

static PAGED_LOOKASIDE_LIST gRawInputLookasideList;
static LIST_ENTRY gRawInputProcessList; /* PROCESSINFO.RawInputListEntry */
BOOLEAN RawInputEnabled = FALSE;

/*
 * The handles of input devices and raw input are plain numbers, which also
 * fit into a handle of a 32-bit program.
 */
HANDLE
FASTCALL
UserNewRawInputHandle(VOID)
{
    static LONG LastHandle = 0x10000;
    LONG Handle;

    do
    {
        Handle = InterlockedIncrement(&LastHandle) & MAXLONG;
    } while (Handle == 0);

    return LongToHandle(Handle);
}

DWORD
APIENTRY
NtUserGetRawInputDeviceInfo(
    _In_opt_ HANDLE hDevice,
    _In_ UINT uiCommand,
    _Inout_opt_ LPVOID pData,
    _Inout_ PUINT pcbSize)
{
    PINPUT_DEVICE_INFO DeviceInfo;
    UINT cbSize, cbRequiredSize;
    UINT Ret = (UINT)-1;

    _SEH2_TRY
    {
        ProbeForRead(pcbSize, sizeof(*pcbSize), sizeof(DWORD));
        cbSize = *pcbSize;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastNtError(_SEH2_GetExceptionCode());
        _SEH2_YIELD(return Ret);
    }
    _SEH2_END;

    AcquireDeviceInfoListMutex();
    for (DeviceInfo = gpInputDeviceInfo; DeviceInfo; DeviceInfo = DeviceInfo->pNextDeviceInfo)
    {
        if (DeviceInfo->hDevice == hDevice)
            break;
    }
    if (!DeviceInfo)
    {
        ReleaseDeviceInfoListMutex();
        EngSetLastError(ERROR_INVALID_HANDLE);
        return Ret;
    }

    UserEnterShared();

    switch (uiCommand)
    {
        case RIDI_PREPARSEDDATA:
            if (DeviceInfo->DeviceType == RIM_TYPEHID)
                cbRequiredSize = DeviceInfo->Hid.CollectionInformation.DescriptorSize;
            else
                cbRequiredSize = 0;
            break;
        case RIDI_DEVICENAME:
            cbRequiredSize = DeviceInfo->DeviceName.Length / sizeof(WCHAR) + sizeof(ANSI_NULL);
            break;
        case RIDI_DEVICEINFO:
            cbRequiredSize = sizeof(RID_DEVICE_INFO);
            break;
        default:
            EngSetLastError(ERROR_INVALID_PARAMETER);
            goto cleanup;
    }

    _SEH2_TRY
    {
        if (!pData)
        {
            ProbeForWrite(pcbSize, sizeof(*pcbSize), sizeof(DWORD));
            *pcbSize = cbRequiredSize;
            Ret = 0;
            _SEH2_LEAVE;
        }

        if (cbSize < cbRequiredSize)
        {
            ProbeForWrite(pcbSize, sizeof(*pcbSize), sizeof(DWORD));
            *pcbSize = cbRequiredSize;
            EngSetLastError(ERROR_INSUFFICIENT_BUFFER);
            _SEH2_LEAVE;
        }

        ProbeForWrite(pData, cbRequiredSize, sizeof(DWORD));
        switch (uiCommand)
        {
            case RIDI_PREPARSEDDATA:
                if (DeviceInfo->DeviceType == RIM_TYPEHID)
                    RtlCopyMemory(pData, DeviceInfo->Hid.PreparsedData, cbRequiredSize);
                break;
            case RIDI_DEVICENAME:
                // As cbSize/cbRequiredSize are in chars, we didn't probe a big enough buffer
                // Do it again
                ProbeForWrite(pData, DeviceInfo->DeviceName.Length + sizeof(UNICODE_NULL), sizeof(DWORD));
                RtlCopyMemory(pData, DeviceInfo->DeviceName.Buffer, DeviceInfo->DeviceName.Length);
                ((WCHAR*)pData)[cbRequiredSize - 1] = UNICODE_NULL;
                break;
            case RIDI_DEVICEINFO:
            {
                PRID_DEVICE_INFO prdi = pData;
                ProbeForRead(&prdi->cbSize, sizeof(prdi->cbSize), sizeof(DWORD));
                if (prdi->cbSize != cbRequiredSize)
                {
                    EngSetLastError(ERROR_INVALID_PARAMETER);
                    _SEH2_YIELD(break);
                }

                ProbeForWrite(prdi, sizeof(*prdi), sizeof(DWORD));
                RtlZeroMemory(prdi, sizeof(*prdi));
                prdi->cbSize = sizeof(*prdi);
                prdi->dwType = DeviceInfo->DeviceType;

                switch (DeviceInfo->DeviceType)
                {
                    case RIM_TYPEMOUSE:
                        prdi->mouse.dwId = DeviceInfo->Mouse.Attributes.MouseIdentifier & ~HORIZONTAL_WHEEL_PRESENT;
                        prdi->mouse.dwNumberOfButtons = DeviceInfo->Mouse.Attributes.NumberOfButtons;
                        prdi->mouse.dwSampleRate = DeviceInfo->Mouse.Attributes.SampleRate;
                        prdi->mouse.fHasHorizontalWheel = !!(DeviceInfo->Mouse.Attributes.MouseIdentifier & HORIZONTAL_WHEEL_PRESENT);
                        break;

                    case RIM_TYPEKEYBOARD:
                        prdi->keyboard.dwType = DeviceInfo->Keyboard.Attributes.KeyboardIdentifier.Type;
                        prdi->keyboard.dwSubType = DeviceInfo->Keyboard.Attributes.KeyboardIdentifier.Subtype;
                        prdi->keyboard.dwKeyboardMode = DeviceInfo->Keyboard.Attributes.KeyboardMode;
                        prdi->keyboard.dwNumberOfFunctionKeys = DeviceInfo->Keyboard.Attributes.NumberOfFunctionKeys;
                        prdi->keyboard.dwNumberOfIndicators = DeviceInfo->Keyboard.Attributes.NumberOfIndicators;
                        prdi->keyboard.dwNumberOfKeysTotal = DeviceInfo->Keyboard.Attributes.NumberOfKeysTotal;
                        break;

                    case RIM_TYPEHID:
                        prdi->hid.dwVendorId = DeviceInfo->Hid.CollectionInformation.VendorID;
                        prdi->hid.dwProductId = DeviceInfo->Hid.CollectionInformation.ProductID;
                        prdi->hid.dwVersionNumber = DeviceInfo->Hid.CollectionInformation.VersionNumber;
                        prdi->hid.usUsagePage = DeviceInfo->Hid.Caps.UsagePage;
                        prdi->hid.usUsage = DeviceInfo->Hid.Caps.Usage;
                        break;

                    default:
                        break;
                }
                break;
            }
            default:
                ASSERT(FALSE);
                break;
        }
        Ret = cbRequiredSize;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastNtError(_SEH2_GetExceptionCode());
    }
    _SEH2_END;

cleanup:
    UserLeave();
    ReleaseDeviceInfoListMutex();
    return Ret;
}


static
INT
RawInputDeviceIndexFromType(
    DWORD dwType)
{
    switch (dwType)
    {
        case RIM_TYPEMOUSE:
            return 0;

        case RIM_TYPEKEYBOARD:
            return 1;

        default:
            return -1;
    }
}

static
PRAWINPUTDEVICE
RawInputRegistrationFromType(
    PPROCESSINFO ppi,
    DWORD dwType)
{
    INT Index = RawInputDeviceIndexFromType(dwType);

    /* An entry that is not registered is empty */
    if (Index < 0 || ppi->RawInputDevices[Index].usUsagePage == 0)
        return NULL;

    return &ppi->RawInputDevices[Index];
}

static
VOID
RawInputUpdateProcess(
    PPROCESSINFO ppi)
{
    BOOL Registered = RawInputRegistrationFromType(ppi, RIM_TYPEMOUSE) ||
                      RawInputRegistrationFromType(ppi, RIM_TYPEKEYBOARD);

    if (Registered && !ppi->RawInputListEntry.Flink)
    {
        InsertTailList(&gRawInputProcessList, &ppi->RawInputListEntry);
    }
    else if (!Registered && ppi->RawInputListEntry.Flink)
    {
        RemoveEntryList(&ppi->RawInputListEntry);
        ppi->RawInputListEntry.Flink = NULL;
    }

    RawInputEnabled = !IsListEmpty(&gRawInputProcessList);
}

VOID
FASTCALL
UserCleanupProcessRawInput(
    PPROCESSINFO ppi)
{
    RtlZeroMemory(ppi->RawInputDevices, sizeof(ppi->RawInputDevices));
    RawInputUpdateProcess(ppi);
}

static
VOID
RawInputWarnUnimplementedFlags(
    const RAWINPUTDEVICE *Device)
{
    BOOL IsMouse = (Device->usUsagePage == HID_USAGE_PAGE_GENERIC &&
                    Device->usUsage == HID_USAGE_GENERIC_MOUSE);
    BOOL IsKeyboard = (Device->usUsagePage == HID_USAGE_PAGE_GENERIC &&
                       Device->usUsage == HID_USAGE_GENERIC_KEYBOARD);
    DWORD PageFlags = Device->dwFlags & (RIDEV_PAGEONLY | RIDEV_EXCLUDE);

    if ((PageFlags == RIDEV_NOLEGACY) && (IsMouse || IsKeyboard))
    {
        DPRINT1("RIDEV_NOLEGACY for raw %s is accepted but not implemented yet.\n",
                IsMouse ? "mouse" : "keyboard");
    }
    else
    {
        if (Device->dwFlags & RIDEV_PAGEONLY)
            DPRINT1("RIDEV_PAGEONLY is accepted but not implemented yet.\n");

        if (Device->dwFlags & RIDEV_EXCLUDE)
            DPRINT1("RIDEV_EXCLUDE is accepted but not implemented yet.\n");
    }

    if (IsMouse && (Device->dwFlags & RIDEV_CAPTUREMOUSE))
        DPRINT1("RIDEV_CAPTUREMOUSE for raw mouse is accepted but not implemented yet.\n");

    if (IsKeyboard && (Device->dwFlags & RIDEV_NOHOTKEYS))
        DPRINT1("RIDEV_NOHOTKEYS for raw keyboard is accepted but not implemented yet.\n");

    if (IsKeyboard && (Device->dwFlags & RIDEV_APPKEYS))
        DPRINT1("RIDEV_APPKEYS for raw keyboard is accepted but not implemented yet.\n");

    if (Device->dwFlags & RIDEV_DEVNOTIFY)
        DPRINT1("RIDEV_DEVNOTIFY is accepted but not implemented yet.\n");
}

static
PUSER_RAWINPUT
RawInputEntryFromHandle(
    PUSER_MESSAGE_QUEUE MessageQueue,
    HRAWINPUT hRawInput)
{
    PLIST_ENTRY Entry;

    if (!MessageQueue || !hRawInput)
        return NULL;

    for (Entry = MessageQueue->RawInputListHead.Flink;
         Entry != &MessageQueue->RawInputListHead;
         Entry = Entry->Flink)
    {
        PUSER_RAWINPUT RawEntry = CONTAINING_RECORD(Entry, USER_RAWINPUT, ListEntry);
        if (RawEntry->hRawInput == hRawInput)
            return RawEntry;
    }

    return NULL;
}

static
VOID
RawInputFreeEntry(
    PUSER_MESSAGE_QUEUE MessageQueue,
    PUSER_RAWINPUT RawEntry)
{
    ASSERT(MessageQueue->cRawInput > 0);
    RemoveEntryList(&RawEntry->ListEntry);
    MessageQueue->cRawInput--;
    ExFreeToPagedLookasideList(&gRawInputLookasideList, RawEntry);
}

CODE_SEG("INIT")
NTSTATUS
NTAPI
InitRawInputImpl(VOID)
{
    InitializeListHead(&gRawInputProcessList);
    ExInitializePagedLookasideList(&gRawInputLookasideList,
                                   NULL,
                                   NULL,
                                   0,
                                   sizeof(USER_RAWINPUT),
                                   'iwar',
                                   256);
    return STATUS_SUCCESS;
}

static
HRAWINPUT
FASTCALL
UserCreateRawInput(
    PTHREADINFO pti,
    DWORD dwType,
    HANDLE hDevice,
    WPARAM wParam,
    CONST VOID *pData,
    UINT cbData)
{
    PUSER_RAWINPUT RawEntry;

    if (!pti || !pti->MessageQueue || !pData)
        return NULL;

    ASSERT(cbData <= sizeof(RawEntry->RawInput.data));
    if (cbData > sizeof(RawEntry->RawInput.data))
        return NULL;

    if (pti->MessageQueue->cRawInput >= MAX_RAWINPUT_PER_QUEUE)
    {
        DPRINT("Dropping raw input, queue %p is not being pumped\n", pti->MessageQueue);
        return NULL;
    }

    RawEntry = ExAllocateFromPagedLookasideList(&gRawInputLookasideList);
    if (!RawEntry)
        return NULL;

    RtlZeroMemory(RawEntry, sizeof(*RawEntry));
    RawEntry->hRawInput = (HRAWINPUT)UserNewRawInputHandle();
    RawEntry->RawInput.header.dwType = dwType;
    RawEntry->RawInput.header.dwSize = sizeof(RAWINPUTHEADER) + cbData;
    RawEntry->RawInput.header.hDevice = hDevice;
    RawEntry->RawInput.header.wParam = wParam;
    RtlCopyMemory(&RawEntry->RawInput.data, pData, cbData);

    InsertTailList(&pti->MessageQueue->RawInputListHead, &RawEntry->ListEntry);
    pti->MessageQueue->cRawInput++;
    return RawEntry->hRawInput;
}

BOOL
FASTCALL
UserFreeRawInput(
    PUSER_MESSAGE_QUEUE MessageQueue,
    HRAWINPUT hRawInput)
{
    PUSER_RAWINPUT RawEntry = RawInputEntryFromHandle(MessageQueue, hRawInput);

    if (!RawEntry)
        return FALSE;

    RawInputFreeEntry(MessageQueue, RawEntry);
    return TRUE;
}

VOID
FASTCALL
UserUpdatePrevRawInput(
    PTHREADINFO pti,
    CONST MSG *pMsg)
{
    if (pti->hPrevRawInput)
    {
        UserFreeRawInput(pti->MessageQueue, pti->hPrevRawInput);
        pti->hPrevRawInput = NULL;
    }

    if (pMsg->message == WM_INPUT &&
        (pMsg->wParam == RIM_INPUT || pMsg->wParam == RIM_INPUTSINK))
    {
        pti->hPrevRawInput = (HRAWINPUT)pMsg->lParam;
    }
}

VOID
FASTCALL
UserCleanupRawInput(
    PUSER_MESSAGE_QUEUE MessageQueue)
{
    while (!IsListEmpty(&MessageQueue->RawInputListHead))
    {
        PUSER_RAWINPUT RawEntry;
        RawEntry = CONTAINING_RECORD(MessageQueue->RawInputListHead.Flink,
                                     USER_RAWINPUT,
                                     ListEntry);
        RawInputFreeEntry(MessageQueue, RawEntry);
    }
}

/* Finds the window of a process that gets the raw input, if it gets it now */
static
PWND
UserGetRawInputTarget(
    PPROCESSINFO ppi,
    DWORD dwType,
    PUSER_MESSAGE_QUEUE pFocusQueue,
    PWND pwndFocus,
    WPARAM *pwParam)
{
    PRAWINPUTDEVICE Registration;
    PWND pWnd;
    BOOL Foreground;

    Registration = RawInputRegistrationFromType(ppi, dwType);
    if (!Registration)
        return NULL;

    Foreground = (pwndFocus && pwndFocus->head.pti->ppi == ppi);
    if (Registration->hwndTarget)
    {
        pWnd = UserGetWindowObject(Registration->hwndTarget);
        if (!pWnd)
            return NULL;
        if (pWnd->head.pti->MessageQueue == pFocusQueue)
            Foreground = TRUE;
    }
    else
    {
        /* Without a window the input follows the focus */
        if (!Foreground)
            return NULL;
        pWnd = pwndFocus;
    }

    if (pFocusQueue->ptiKeyboard && pWnd->head.pti->rpdesk != pFocusQueue->ptiKeyboard->rpdesk)
        return NULL;

    if (!Foreground)
    {
        /* RIDEV_EXINPUTSINK: only what the foreground process does not take */
        if (!(Registration->dwFlags & RIDEV_INPUTSINK) &&
            (!(Registration->dwFlags & RIDEV_EXINPUTSINK) ||
             (pwndFocus && RawInputRegistrationFromType(pwndFocus->head.pti->ppi, dwType))))
        {
            return NULL;
        }
    }

    *pwParam = Foreground ? RIM_INPUT : RIM_INPUTSINK;
    return pWnd;
}

/* Sends WM_INPUT to the window of each process that is registered for this type of device */
VOID
FASTCALL
UserPostRawInput(
    DWORD dwType,
    HANDLE hDevice,
    CONST VOID *pData,
    UINT cbData)
{
    PUSER_MESSAGE_QUEUE pFocusQueue;
    PLIST_ENTRY Entry;
    PWND pWnd, pwndFocus;
    PTHREADINFO pti;
    WPARAM wParam;
    HRAWINPUT hRawInput;

    pFocusQueue = IntGetFocusMessageQueue();
    if (!pFocusQueue)
        return;

    pwndFocus = pFocusQueue->spwndFocus;
    if (!pwndFocus)
        pwndFocus = pFocusQueue->spwndActive;

    for (Entry = gRawInputProcessList.Flink; Entry != &gRawInputProcessList; Entry = Entry->Flink)
    {
        MSG Msg = {0};

        pWnd = UserGetRawInputTarget(CONTAINING_RECORD(Entry, PROCESSINFO, RawInputListEntry),
                                     dwType, pFocusQueue, pwndFocus, &wParam);
        if (!pWnd)
            continue;

        pti = pWnd->head.pti;
        hRawInput = UserCreateRawInput(pti, dwType, hDevice, wParam, pData, cbData);
        if (!hRawInput)
            continue;

        Msg.hwnd = UserHMGetHandle(pWnd);
        Msg.message = WM_INPUT;
        Msg.wParam = wParam;
        Msg.lParam = (LPARAM)hRawInput;
        Msg.time = EngGetTickCount32();
        Msg.pt = gpsi->ptCursor;

        if (!MsqPostMessage(pti, &Msg, TRUE, QS_RAWINPUT, 0, 0))
            UserFreeRawInput(pti->MessageQueue, hRawInput);
    }
}

/* Copies to the caller of a system call, sets the last error if that fails */
static
BOOL
RawInputCopyToUser(
    PVOID pUnsafe,
    const VOID *pSafe,
    SIZE_T Size)
{
    NTSTATUS Status = MmCopyToCaller(pUnsafe, pSafe, Size);

    if (!NT_SUCCESS(Status))
        SetLastNtError(Status);
    return NT_SUCCESS(Status);
}

static
DWORD
RawInputCopyData(
    PRAWINPUT RawInput,
    UINT uiCommand,
    LPVOID pData,
    PUINT pcbSize,
    UINT cbSizeHeader)
{
    UINT OutputDataSize, BufferSize;
    NTSTATUS Status;

    if (cbSizeHeader != sizeof(RAWINPUTHEADER) || !pcbSize)
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return ~0u;
    }

    switch (uiCommand)
    {
        case RID_INPUT:
            OutputDataSize = RawInput->header.dwSize;
            break;

        case RID_HEADER:
            OutputDataSize = sizeof(RAWINPUTHEADER);
            break;

        default:
            EngSetLastError(ERROR_INVALID_PARAMETER);
            return ~0u;
    }

    if (!pData)
    {
        if (!RawInputCopyToUser(pcbSize, &OutputDataSize, sizeof(*pcbSize)))
            return ~0u;
        EngSetLastError(ERROR_SUCCESS);
        return 0;
    }

    Status = MmCopyFromCaller(&BufferSize, pcbSize, sizeof(BufferSize));
    if (!NT_SUCCESS(Status))
    {
        SetLastNtError(Status);
        return ~0u;
    }

    if (BufferSize < OutputDataSize)
    {
        if (RawInputCopyToUser(pcbSize, &OutputDataSize, sizeof(*pcbSize)))
            EngSetLastError(ERROR_INSUFFICIENT_BUFFER);
        return ~0u;
    }

    /* The header is at the start of the structure */
    if (!RawInputCopyToUser(pData, RawInput, OutputDataSize))
        return ~0u;

    return OutputDataSize;
}

/* This file is pretty deeply inspired by how wine seems to do it, but wine can't be DIRECTLY used. */
static
DWORD
UserGetRawInputBuffer(
    PRAWINPUT pData,
    PUINT pcbSize)
{
    PTHREADINFO pti;
    PUSER_MESSAGE_QUEUE MessageQueue;
    PUSER_RAWINPUT RawEntry;
    PLIST_ENTRY Entry, NextEntry;
    UINT BufferSize = 0, UsedSize = 0, Count = 0;
    NTSTATUS Status;

    pti = PsGetCurrentThreadWin32Thread();
    MessageQueue = pti ? pti->MessageQueue : NULL;
    if (!MessageQueue)
        return RawInputCopyToUser(pcbSize, &BufferSize, sizeof(*pcbSize)) ? 0 : ~0u;

    Entry = MessageQueue->HardwareMessagesListHead.Flink;
    if (!pData)
    {
        while (Entry != &MessageQueue->HardwareMessagesListHead)
        {
            PUSER_MESSAGE Message = CONTAINING_RECORD(Entry, USER_MESSAGE, ListEntry);
            if (Message->Msg.message == WM_INPUT)
            {
                RawEntry = RawInputEntryFromHandle(MessageQueue, (HRAWINPUT)Message->Msg.lParam);
                BufferSize = RawEntry ? RawEntry->RawInput.header.dwSize : 0;
                if (!RawInputCopyToUser(pcbSize, &BufferSize, sizeof(*pcbSize)))
                    return ~0u;
                EngSetLastError(ERROR_SUCCESS);
                return 0;
            }
            Entry = Entry->Flink;
        }

        return RawInputCopyToUser(pcbSize, &BufferSize, sizeof(*pcbSize)) ? 0 : ~0u;
    }

    Status = MmCopyFromCaller(&BufferSize, pcbSize, sizeof(BufferSize));
    if (!NT_SUCCESS(Status))
    {
        SetLastNtError(Status);
        return ~0u;
    }

    while (Entry != &MessageQueue->HardwareMessagesListHead)
    {
        PUSER_MESSAGE Message;
        UINT RawSize;

        NextEntry = Entry->Flink;
        Message = CONTAINING_RECORD(Entry, USER_MESSAGE, ListEntry);
        Entry = NextEntry;

        if (Message->Msg.message != WM_INPUT)
            continue;

        /* A hook or window procedure can get here while the peek still holds this message */
        if ((ULONG_PTR)Message == MessageQueue->idSysPeek)
            continue;

        RawEntry = RawInputEntryFromHandle(MessageQueue, (HRAWINPUT)Message->Msg.lParam);
        if (!RawEntry)
            continue;

        RawSize = RawEntry->RawInput.header.dwSize;
        if (RawSize > BufferSize - UsedSize)
        {
            if (Count == 0)
            {
                if (RawInputCopyToUser(pcbSize, &RawSize, sizeof(*pcbSize)))
                    EngSetLastError(ERROR_INSUFFICIENT_BUFFER);
                return ~0u;
            }
            break;
        }

        if (!RawInputCopyToUser((PBYTE)pData + UsedSize, &RawEntry->RawInput, RawSize))
            return Count ? Count : ~0u;
        UsedSize += RawSize;
        Count++;

        ClearMsgBitsMask(pti, Message->QS_Flags);
        MsqDestroyMessage(Message);
        RawInputFreeEntry(MessageQueue, RawEntry);
    }

    return Count;
}

DWORD
APIENTRY
NtUserGetRawInputBuffer(
    PRAWINPUT pData,
    PUINT pcbSize,
    UINT cbSizeHeader)
{
    DWORD Ret;

    if (cbSizeHeader != sizeof(RAWINPUTHEADER) || !pcbSize)
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return ~0u;
    }

    UserEnterExclusive();
    Ret = UserGetRawInputBuffer(pData, pcbSize);
    UserLeave();
    return Ret;
}

DWORD
APIENTRY
NtUserGetRawInputDeviceList(
    _Out_opt_ PRAWINPUTDEVICELIST pRawInputDeviceList,
    _Inout_ PUINT puiNumDevices,
    _In_ UINT cbSize)
{
    PINPUT_DEVICE_INFO DeviceInfo;
    UINT cDevices = 0, i, Ret = (UINT)-1;

    if (cbSize != sizeof(RAWINPUTDEVICELIST))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return Ret;
    }

    AcquireDeviceInfoListMutex();
    for (DeviceInfo = gpInputDeviceInfo; DeviceInfo; DeviceInfo = DeviceInfo->pNextDeviceInfo)
        cDevices++;

    UserEnterShared();

    _SEH2_TRY
    {
        if (!pRawInputDeviceList)
        {
            ProbeForWrite(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
            *puiNumDevices = cDevices;
            Ret = 0;
            _SEH2_LEAVE;
        }

        ProbeForRead(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
        if (*puiNumDevices < cDevices)
        {
            ProbeForWrite(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
            *puiNumDevices = cDevices;
            EngSetLastError(ERROR_INSUFFICIENT_BUFFER);
            _SEH2_LEAVE;
        }

        ProbeForWrite(pRawInputDeviceList, cDevices * sizeof(*pRawInputDeviceList), sizeof(PVOID));
        for (DeviceInfo = gpInputDeviceInfo, i = 0; DeviceInfo && i < cDevices; DeviceInfo = DeviceInfo->pNextDeviceInfo, i++)
        {
            pRawInputDeviceList[i].hDevice = DeviceInfo->hDevice;
            pRawInputDeviceList[i].dwType = DeviceInfo->DeviceType;
        }
        Ret = cDevices;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastNtError(_SEH2_GetExceptionCode());
    }
    _SEH2_END;

    UserLeave();
    ReleaseDeviceInfoListMutex();
    return Ret;
}

DWORD
NTAPI
NtUserGetRawInputData(
    HRAWINPUT hRawInput,
    UINT uiCommand,
    LPVOID pData,
    PUINT pcbSize,
    UINT cbSizeHeader)
{
    PTHREADINFO pti;
    PUSER_MESSAGE_QUEUE MessageQueue;
    PUSER_RAWINPUT RawEntry;
    DWORD Ret;

    if (cbSizeHeader != sizeof(RAWINPUTHEADER) || !pcbSize)
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return ~0u;
    }

    if (!hRawInput)
    {
        EngSetLastError(ERROR_INVALID_HANDLE);
        return ~0u;
    }

    UserEnterExclusive();

    pti = PsGetCurrentThreadWin32Thread();
    MessageQueue = pti ? pti->MessageQueue : NULL;
    RawEntry = RawInputEntryFromHandle(MessageQueue, hRawInput);
    if (RawEntry)
    {
        Ret = RawInputCopyData(&RawEntry->RawInput, uiCommand, pData, pcbSize, cbSizeHeader);
    }
    else
    {
        EngSetLastError(ERROR_INVALID_HANDLE);
        Ret = ~0u;
    }

    UserLeave();
    return Ret;
}


DWORD
APIENTRY
NtUserGetRegisteredRawInputDevices(
    _Out_opt_ PRAWINPUTDEVICE pRawInputDevices,
    _Inout_ PUINT puiNumDevices,
    _In_ UINT cbSize)
{
    RAWINPUTDEVICE Registrations[2];
    PPROCESSINFO ppi;
    PRAWINPUTDEVICE Registration;
    UINT cDevices = 0, uiNumDevices, Ret = (UINT)-1;

    if (cbSize != sizeof(*pRawInputDevices))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return Ret;
    }

    UserEnterShared();

    ppi = PsGetCurrentProcessWin32Process();

    /* Snapshot the registrations, ordered by usage like Windows does */
    Registration = RawInputRegistrationFromType(ppi, RIM_TYPEMOUSE);
    if (Registration)
        Registrations[cDevices++] = *Registration;

    Registration = RawInputRegistrationFromType(ppi, RIM_TYPEKEYBOARD);
    if (Registration)
        Registrations[cDevices++] = *Registration;

    _SEH2_TRY
    {
        if (!pRawInputDevices)
        {
            ProbeForWrite(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
            *puiNumDevices = cDevices;
            Ret = 0;
            _SEH2_LEAVE;
        }

        ProbeForRead(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
        uiNumDevices = *puiNumDevices;
        if (uiNumDevices == 0)
        {
            EngSetLastError(ERROR_INVALID_PARAMETER);
            _SEH2_LEAVE;
        }

        /* Windows raises an access violation for counts it cannot probe */
        if (uiNumDevices > MAXULONG / sizeof(*pRawInputDevices))
        {
            EngSetLastError(ERROR_NOACCESS);
            _SEH2_LEAVE;
        }

        ProbeForWrite(pRawInputDevices, uiNumDevices * sizeof(*pRawInputDevices), sizeof(PVOID));
        if (uiNumDevices < cDevices)
        {
            ProbeForWrite(puiNumDevices, sizeof(*puiNumDevices), sizeof(DWORD));
            *puiNumDevices = cDevices;
            EngSetLastError(ERROR_INSUFFICIENT_BUFFER);
            _SEH2_LEAVE;
        }

        RtlCopyMemory(pRawInputDevices, Registrations, cDevices * sizeof(*pRawInputDevices));
        Ret = cDevices;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        SetLastNtError(_SEH2_GetExceptionCode());
    }
    _SEH2_END;

    UserLeave();
    return Ret;
}

static
BOOL
UserRegisterRawInputDevices(
    IN PCRAWINPUTDEVICE pRawInputDevices,
    IN UINT uiNumDevices)
{
    PPROCESSINFO ppi = PsGetCurrentProcessWin32Process();
    UINT i;

    for (i = 0; i < uiNumDevices; ++i)
    {
        INT Index;
        RAWINPUTDEVICE SafeDevice;
        const RAWINPUTDEVICE *Device = &SafeDevice;
        NTSTATUS Status;

        Status = MmCopyFromCaller(&SafeDevice, &pRawInputDevices[i], sizeof(SafeDevice));
        if (!NT_SUCCESS(Status))
        {
            SetLastNtError(Status);
            return FALSE;
        }

        if ((Device->dwFlags & RIDEV_INPUTSINK) && !Device->hwndTarget)
        {
            EngSetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        if ((Device->dwFlags & RIDEV_REMOVE) && Device->hwndTarget)
        {
            EngSetLastError(ERROR_INVALID_PARAMETER);
            return FALSE;
        }

        RawInputWarnUnimplementedFlags(Device);

        if (Device->usUsagePage != HID_USAGE_PAGE_GENERIC)
            continue;

        if (Device->usUsage == HID_USAGE_GENERIC_MOUSE)
            Index = 0;
        else if (Device->usUsage == HID_USAGE_GENERIC_KEYBOARD)
            Index = 1;
        else
            continue;

        if (Device->dwFlags & RIDEV_REMOVE)
            RtlZeroMemory(&ppi->RawInputDevices[Index], sizeof(RAWINPUTDEVICE));
        else
            ppi->RawInputDevices[Index] = *Device;
        RawInputUpdateProcess(ppi);
    }

    return TRUE;
}

BOOL
APIENTRY
NtUserRegisterRawInputDevices(
    IN PCRAWINPUTDEVICE pRawInputDevices,
    IN UINT uiNumDevices,
    IN UINT cbSize)
{
    BOOL Ret;

    if (!pRawInputDevices || !uiNumDevices || cbSize != sizeof(RAWINPUTDEVICE))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    UserEnterExclusive();
    Ret = UserRegisterRawInputDevices(pRawInputDevices, uiNumDevices);
    UserLeave();
    return Ret;
}
