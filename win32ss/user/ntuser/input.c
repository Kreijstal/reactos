/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS Win32k subsystem
 * PURPOSE:          General input functions
 * FILE:             win32ss/user/ntuser/input.c
 * PROGRAMERS:       Casper S. Hornstrup (chorns@users.sourceforge.net)
 *                   Rafal Harabien (rafalh@reactos.org)
 */

#include <win32k.h>
DBG_DEFAULT_CHANNEL(UserInput);

/* LastRITEventTickCount update cycle has been adjusted from 60s to 1s since NT6 */
#if (NTDDI_VERSION < NTDDI_VISTA)
#define LAST_RIT_EVENT_UPDATE_INTERVAL 60000UL
#else
#define LAST_RIT_EVENT_UPDATE_INTERVAL 1000UL
#endif

static
VOID NTAPI
RITReadApc(
    _In_ PVOID ApcContext,
    _In_ PIO_STATUS_BLOCK IoStatusBlock,
    _In_ ULONG Reserved);

/* GLOBALS *******************************************************************/

PTHREADINFO ptiRawInput;
PKTIMER MasterTimer = NULL;
PATTACHINFO gpai = NULL;
INT paiCount = 0;
LONG gKeyboardFlags;
PKEVENT gKeyboardUpdatesEvent;
PINPUT_DEVICE_INFO gpInputDeviceInfo = NULL;
PERESOURCE gpDeviceInfoListMutex = NULL;

static DWORD gNumberOfKeyboards = 0;
static DWORD LastInputTick = 0;
static BOOL gbMonitorOff = FALSE;
static PKEVENT gDeviceListChangedEvent;

/* FUNCTIONS *****************************************************************/

/*
 * IntLastInputTick
 *
 * Updates or gets last input tick count
 */
static DWORD FASTCALL
IntLastInputTick(BOOL bUpdate)
{
    if (bUpdate)
    {
        LastInputTick = EngGetTickCount32();
        if (gpsi)
        {
            gpsi->dwLastRITEventTickCount = LastInputTick;
            if (gpsi->dwLastRITEventTickCount - gpsi->dwLastSystemRITEventTickCountUpdate >
                LAST_RIT_EVENT_UPDATE_INTERVAL)
            {
                SharedUserData->LastSystemRITEventTickCount = LastInputTick;
                gpsi->dwLastSystemRITEventTickCountUpdate = LastInputTick;
            }
        }
    }
    return LastInputTick;
}

/*
 * IntSetMonitorPower
 *
 * Asks the driver of every display to turn its monitor on or off. A driver
 * without power management just refuses. The user lock serializes the callers.
 */
VOID FASTCALL
IntSetMonitorPower(_In_ BOOL bOn)
{
    VIDEO_POWER_MANAGEMENT Power;
    DWORD cbReturned;
    ULONG i;

    ASSERT(UserIsEnteredExclusive());

    if (gbMonitorOff == !bOn || !gpmdev)
        return;

    for (i = 0; i < gpmdev->cDev; i++)
    {
        PPDEVOBJ ppdev = gpmdev->dev[i].ppdev;

        if (!ppdev->pGraphicsDevice || !ppdev->pGraphicsDevice->DeviceObject)
            continue;
        RtlZeroMemory(&Power, sizeof(Power));
        Power.Length = sizeof(Power);
        Power.PowerState = bOn ? VideoPowerOn : VideoPowerOff;
        if (EngDeviceIoControl((HANDLE)ppdev->pGraphicsDevice->DeviceObject,
                               IOCTL_VIDEO_SET_POWER_MANAGEMENT,
                               &Power, sizeof(Power), NULL, 0, &cbReturned) != ERROR_SUCCESS)
        {
            TRACE("Display %lu has no power management\n", i);
        }
    }

    gbMonitorOff = !bOn;
}

/*
 * DoTheScreenSaver
 *
 * Check if screensaver should be started and sends message to SAS window
 */
VOID FASTCALL
DoTheScreenSaver(VOID)
{
    DWORD Test, TO;

    if (gspv.iScrSaverTimeout > 0) // Zero means Off.
    {
        Test = EngGetTickCount32();
        Test = Test - LastInputTick;
        TO = 1000 * gspv.iScrSaverTimeout;
        if (Test > TO)
        {
            TRACE("Screensaver Message Start! Tick %lu Timeout %d \n", Test, gspv.iScrSaverTimeout);

            if (ppiScrnSaver) // We are or we are not the screensaver, prevent reentry...
            {
                if (!(ppiScrnSaver->W32PF_flags & W32PF_IDLESCREENSAVER))
                {
                    ppiScrnSaver->W32PF_flags |= W32PF_IDLESCREENSAVER;
                    ERR("Screensaver is Idle\n");
                }
            }
            else
            {
                PUSER_MESSAGE_QUEUE ForegroundQueue = IntGetFocusMessageQueue();
                if (ForegroundQueue && ForegroundQueue->spwndActive)
                    UserPostMessage(hwndSAS, WM_LOGONNOTIFY, LN_START_SCREENSAVE, 1); // lParam 1 == Secure
                else
                    UserPostMessage(hwndSAS, WM_LOGONNOTIFY, LN_START_SCREENSAVE, 0);
            }
        }
    }
}

/*
 * CreateInputDevice
 *
 * Create input device structure
 *
 */
static
PINPUT_DEVICE_INFO
CreateInputDevice(
    _In_ UCHAR DeviceType,
    _In_ PUNICODE_STRING DeviceName)
{
    PINPUT_DEVICE_INFO DeviceInfo;

    DeviceInfo = ExAllocatePoolWithTag(PagedPool, sizeof(*DeviceInfo) + DeviceName->Length + sizeof(UNICODE_NULL), USERTAG_PNP);
    if (!DeviceInfo)
    {
        ERR("Failed to allocate memory for INPUT_DEVICE_INFO\n");
        return NULL;
    }

    RtlZeroMemory(DeviceInfo, sizeof(*DeviceInfo));
    DeviceInfo->hDevice = UserNewRawInputHandle();
    DeviceInfo->DeviceType = DeviceType;
    DeviceInfo->DeviceName.Buffer = (PWCH)(DeviceInfo + 1);
    DeviceInfo->DeviceName.MaximumLength = DeviceName->Length + sizeof(UNICODE_NULL);
    RtlCopyUnicodeString(&DeviceInfo->DeviceName, DeviceName);

    AcquireDeviceInfoListMutex();
    DeviceInfo->pNextDeviceInfo = gpInputDeviceInfo;
    gpInputDeviceInfo = DeviceInfo;
    ReleaseDeviceInfoListMutex();

    KeSetEvent(gDeviceListChangedEvent, EVENT_INCREMENT, FALSE);
    return DeviceInfo;
}

/*
 * IntWaitForInputDevice
 *
 * The devices are opened for asynchronous access, so a request can be pending. No read
 * may be active, because it would use the same event.
 */
NTSTATUS
IntWaitForInputDevice(
    _In_ HANDLE Handle,
    _In_ PIO_STATUS_BLOCK Iosb,
    _In_ NTSTATUS Status)
{
    if (Status == STATUS_PENDING)
    {
        ZwWaitForSingleObject(Handle, FALSE, NULL);
        Status = Iosb->Status;
    }
    return Status;
}

/*
 * OpenInputDevice
 *
 * Opens input device for asynchronous access
 */
static
NTSTATUS NTAPI
OpenInputDevice(
    _In_ PINPUT_DEVICE_INFO DeviceInfo)
{
    OBJECT_ATTRIBUTES ObjectAttributes;
    NTSTATUS Status;
    IO_STATUS_BLOCK Iosb;

    InitializeObjectAttributes(&ObjectAttributes,
                               &DeviceInfo->DeviceName,
                               OBJ_KERNEL_HANDLE,
                               NULL,
                               NULL);

    /* Read only and shared for writing, so an app can still open the device without read access */
    Status = ZwOpenFile(&DeviceInfo->Handle,
                        FILE_READ_DATA | SYNCHRONIZE,
                        &ObjectAttributes,
                        &Iosb,
                        FILE_SHARE_WRITE,
                        0);
    if (!NT_SUCCESS(Status))
    {
        ERR("ZwOpenFile('%wZ') failed with status 0x%08x\n", &DeviceInfo->DeviceName, Status);
        return Status;
    }

    if (DeviceInfo->DeviceType == RIM_TYPEKEYBOARD)
    {
        Status = ZwDeviceIoControlFile(DeviceInfo->Handle,
                                       NULL,
                                       NULL,
                                       NULL,
                                       &DeviceInfo->Iosb,
                                       IOCTL_KEYBOARD_QUERY_ATTRIBUTES,
                                       NULL, 0,
                                       &DeviceInfo->Keyboard.Attributes,
                                       sizeof(DeviceInfo->Keyboard.Attributes));
        Status = IntWaitForInputDevice(DeviceInfo->Handle, &DeviceInfo->Iosb, Status);
        if (!NT_SUCCESS(Status))
        {
            ERR("ZwDeviceIoControlFile('%wZ', IOCTL_KEYBOARD_QUERY_ATTRIBUTES) failed with status 0x%08x\n", &DeviceInfo->DeviceName, Status);
        }
        UserInitKeyboard(DeviceInfo->Handle);
        InterlockedOr(&gKeyboardFlags, KBD_UPDATE_LEDS | KBD_UPDATE_TYPEMATIC);
        KeSetEvent(gKeyboardUpdatesEvent, IO_NO_INCREMENT, FALSE);
    }
    else if (DeviceInfo->DeviceType == RIM_TYPEMOUSE)
    {
        Status = ZwDeviceIoControlFile(DeviceInfo->Handle,
                                       NULL,
                                       NULL,
                                       NULL,
                                       &DeviceInfo->Iosb,
                                       IOCTL_MOUSE_QUERY_ATTRIBUTES,
                                       NULL, 0,
                                       &DeviceInfo->Mouse.Attributes,
                                       sizeof(DeviceInfo->Mouse.Attributes));
        Status = IntWaitForInputDevice(DeviceInfo->Handle, &DeviceInfo->Iosb, Status);
        if (!NT_SUCCESS(Status))
        {
            ERR("ZwDeviceIoControlFile('%wZ', IOCTL_MOUSE_QUERY_ATTRIBUTES) failed with status 0x%08x\n", &DeviceInfo->DeviceName, Status);
        }
    }

    return STATUS_SUCCESS;
}

static
VOID
CloseInputDevice(
    _In_ PINPUT_DEVICE_INFO DeviceInfo)
{
    HANDLE Handle = DeviceInfo->Handle;
    IO_STATUS_BLOCK Iosb; /* Not the one of the read, which would look successful */

    /* The device could not be opened */
    if (!Handle)
        return;

    /* The cancelled read still calls RITReadApc, which needs DeviceInfo. The call
     * comes before ZwCancelIoFile returns, unless this thread disabled its APCs. */
    ASSERT(!KeAreApcsDisabled());
    DeviceInfo->Handle = NULL; /* No new read */
    (void)ZwCancelIoFile(Handle, &Iosb);
    ASSERT(!DeviceInfo->ReadActive);

    ObCloseHandle(Handle, KernelMode);
}

static
VOID
StartReadInputDevice(
    _In_ PINPUT_DEVICE_INFO DeviceInfo)
{
    PVOID Buffer;
    SIZE_T BufferSize;
    LARGE_INTEGER ByteOffset;

    ByteOffset.QuadPart = (LONGLONG)0;

    if (DeviceInfo->DeviceType == RIM_TYPEKEYBOARD)
    {
        Buffer = &DeviceInfo->Keyboard.Data,
        BufferSize = sizeof(DeviceInfo->Keyboard.Data);
    }
    else if (DeviceInfo->DeviceType == RIM_TYPEMOUSE)
    {
        Buffer = &DeviceInfo->Mouse.Data,
        BufferSize = sizeof(DeviceInfo->Mouse.Data);
    }
    else
        return;

    DeviceInfo->ReadActive = TRUE;
    DeviceInfo->Status = ZwReadFile(
        DeviceInfo->Handle,
        NULL,
        RITReadApc,
        DeviceInfo,
        &DeviceInfo->Iosb,
        Buffer,
        BufferSize,
        &ByteOffset,
        NULL);
    if (!NT_SUCCESS(DeviceInfo->Status))
        DeviceInfo->ReadActive = FALSE;
}

static
VOID NTAPI
RITReadApc(
    _In_ PVOID ApcContext,
    _In_ PIO_STATUS_BLOCK IoStatusBlock,
    _In_ ULONG Reserved)
{
    PINPUT_DEVICE_INFO DeviceInfo = ApcContext;

    DeviceInfo->ReadActive = FALSE;

    /* The device is being closed */
    if (!DeviceInfo->Handle)
        return;

    if (NT_SUCCESS(IoStatusBlock->Status))
    {
        if (DeviceInfo->DeviceType == RIM_TYPEKEYBOARD)
        {
            TRACE("KeyboardEvent: %s %04x\n",
                  (DeviceInfo->Keyboard.Data.Flags & KEY_BREAK) ? "up" : "down",
                  DeviceInfo->Keyboard.Data.MakeCode);

            /* Set LastInputTick */
            IntLastInputTick(TRUE);

            /* Process data */
            UserEnterExclusive();
            IntSetMonitorPower(TRUE);
            UserProcessKeyboardInput(DeviceInfo, &DeviceInfo->Keyboard.Data);
            UserLeave();
        }
        else if (DeviceInfo->DeviceType == RIM_TYPEMOUSE)
        {
            TRACE("MouseEvent\n");

            /* Set LastInputTick */
            IntLastInputTick(TRUE);

            /* Process data */
            UserEnterExclusive();
            IntSetMonitorPower(TRUE);
            UserProcessMouseInput(DeviceInfo, &DeviceInfo->Mouse.Data);
            UserLeave();
        }
    }

    StartReadInputDevice(DeviceInfo);
}

static
VOID
ProcessDeviceChanges(
    VOID)
{
    PINPUT_DEVICE_INFO DeviceInfo;
    NTSTATUS Status;
    DWORD PreviousNumberOfKeyboards = gNumberOfKeyboards;
    DWORD NumberOfKeyboards = 0;
    DWORD NumberOfMice = 0;
    DWORD MaxNumberOfButtons = 0;
    BOOL HasMouseWheel = FALSE;
#if (_WIN32_WINNT >= 0x0600)
    BOOL HasHorizontalMouseWheel = FALSE;
#endif
    DWORD MaxFunctionKeys = 0;

    AcquireDeviceInfoListMutex();
    for (DeviceInfo = gpInputDeviceInfo; DeviceInfo; DeviceInfo = DeviceInfo->pNextDeviceInfo)
    {
        if (!DeviceInfo->Handle)
        {
            Status = OpenInputDevice(DeviceInfo);
            if (NT_SUCCESS(Status))
            {
                if (DeviceInfo->DeviceType == RIM_TYPEKEYBOARD)
                {
                    TRACE("Keyboard connected!\n");
                }
                else if (DeviceInfo->DeviceType == RIM_TYPEMOUSE)
                {
                    TRACE("Mouse connected!\n");
                }
                StartReadInputDevice(DeviceInfo);
            }
        }

        if (DeviceInfo->DeviceType == RIM_TYPEKEYBOARD)
        {
            NumberOfKeyboards++;

            if (DeviceInfo->Keyboard.Attributes.KeyboardIdentifier.Type == 4 /* Enhanced 101- or 102-key keyboard */ ||
                DeviceInfo->Keyboard.Attributes.KeyboardIdentifier.Type == 7 /* Japanese keyboard */ ||
                DeviceInfo->Keyboard.Attributes.KeyboardIdentifier.Type == 8 /* Korean keyboard */)
            {
                DWORD FunctionKeys = DeviceInfo->Keyboard.Attributes.NumberOfFunctionKeys;
                /* Keep current keyboard description */
                gKeyboardInfo = DeviceInfo->Keyboard.Attributes;
                if (FunctionKeys > MaxFunctionKeys)
                    MaxFunctionKeys = FunctionKeys;
            }
        }
        else if (DeviceInfo->DeviceType == RIM_TYPEMOUSE)
        {
            DWORD MouseIdentifier = DeviceInfo->Mouse.Attributes.MouseIdentifier & ~HORIZONTAL_WHEEL_PRESENT;
            DWORD NumberOfButtons = DeviceInfo->Mouse.Attributes.NumberOfButtons;

            NumberOfMice++;
            if (NumberOfButtons > MaxNumberOfButtons)
                MaxNumberOfButtons = NumberOfButtons;
            HasMouseWheel |= MouseIdentifier == WHEELMOUSE_I8042_HARDWARE
                          || MouseIdentifier == WHEELMOUSE_SERIAL_HARDWARE
                          || MouseIdentifier == WHEELMOUSE_HID_HARDWARE;
#if (_WIN32_WINNT >= 0x0600)
            HasHorizontalMouseWheel |= DeviceInfo->Mouse.Attributes.MouseIdentifier & HORIZONTAL_WHEEL_PRESENT;
#endif
        }
    }
    ReleaseDeviceInfoListMutex();

    /* Update metrics */
    gpsi->aiSysMet[SM_MOUSEPRESENT] = NumberOfMice > 0 ? 1 : 0;
    gpsi->aiSysMet[SM_CMOUSEBUTTONS] = MaxNumberOfButtons;
    gpsi->aiSysMet[SM_MOUSEWHEELPRESENT] = HasMouseWheel ? 1 : 0;
#if (_WIN32_WINNT >= 0x0600)
    gpsi->aiSysMet[SM_MOUSEHORIZONTALWHEELPRESENT] = HasHorizontalMouseWheel ? 1 : 0;
#endif
    /* FIXME: show/hide cursor depending of mouse presence */
    TRACE("Mouse present %u, buttons %u, wheel %u\n",
          gpsi->aiSysMet[SM_MOUSEPRESENT],
          gpsi->aiSysMet[SM_CMOUSEBUTTONS],
          gpsi->aiSysMet[SM_MOUSEWHEELPRESENT]);

    if (PreviousNumberOfKeyboards == 0 && NumberOfKeyboards > 0)
    {
        UserEnterExclusive();
        // Register the Window hotkey.
        UserRegisterHotKey(PWND_BOTTOM, IDHK_WINKEY, MOD_WIN, 0);
        // Register the Window Snap hotkey.
        UserRegisterHotKey(PWND_BOTTOM, IDHK_SNAP_LEFT, MOD_WIN, VK_LEFT);
        UserRegisterHotKey(PWND_BOTTOM, IDHK_SNAP_RIGHT, MOD_WIN, VK_RIGHT);
        UserRegisterHotKey(PWND_BOTTOM, IDHK_SNAP_UP, MOD_WIN, VK_UP);
        UserRegisterHotKey(PWND_BOTTOM, IDHK_SNAP_DOWN, MOD_WIN, VK_DOWN);
        // Register the debug hotkeys.
        SetDebugHotKeys();
        UserLeave();
    }
    else if (PreviousNumberOfKeyboards > 0 && NumberOfKeyboards == 0)
    {
        UserEnterExclusive();
        // Unregister the Window hotkey.
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_WINKEY);
        // Unregister the Window Snap hotkey.
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_SNAP_LEFT);
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_SNAP_RIGHT);
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_SNAP_UP);
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_SNAP_DOWN);
        // Unregister the debug hotkeys.
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_F12);
        UserUnregisterHotKey(PWND_BOTTOM, IDHK_SHIFTF12);
        UserLeave();
    }
    gNumberOfKeyboards = NumberOfKeyboards;
    gKeyboardInfo.NumberOfFunctionKeys = MaxFunctionKeys;
    TRACE("Keyboard type %u, subtype %u and number of func keys %u\n",
          gKeyboardInfo.KeyboardIdentifier.Type,
          gKeyboardInfo.KeyboardIdentifier.Subtype,
          gKeyboardInfo.NumberOfFunctionKeys);
}

static
VOID
ProcessKeyboardUpdates(
    VOID)
{
    PINPUT_DEVICE_INFO DeviceInfo;
    KEYBOARD_TYPEMATIC_PARAMETERS GlobalTypematic, LocalTypematic;
    /* Nobody waits for these requests, so they can end after we return */
    static IO_STATUS_BLOCK Iosb;
    DWORD Updates;

    Updates = InterlockedExchange(&gKeyboardFlags, 0);
    if (!Updates)
        return;

    RtlZeroMemory(&LocalTypematic, sizeof(LocalTypematic));
    RtlZeroMemory(&GlobalTypematic, sizeof(GlobalTypematic));
    GlobalTypematic.Rate = gspv.dwKbdSpeed;
    GlobalTypematic.Delay = gspv.iKbdDelay;

    AcquireDeviceInfoListMutex();
    for (DeviceInfo = gpInputDeviceInfo; DeviceInfo; DeviceInfo = DeviceInfo->pNextDeviceInfo)
    {
        if (!DeviceInfo->Handle || DeviceInfo->DeviceType != RIM_TYPEKEYBOARD)
            continue;

        if (Updates & KBD_UPDATE_LEDS)
        {
            /* Update the lights on the hardware */
            ZwDeviceIoControlFile(DeviceInfo->Handle,
                                  NULL,
                                  NULL,
                                  NULL,
                                  &Iosb,
                                  IOCTL_KEYBOARD_SET_INDICATORS,
                                  &gIndicators, sizeof(gIndicators),
                                  NULL, 0);
        }

        if (Updates & KBD_UPDATE_TYPEMATIC)
        {
            /* Update typematic */
#define CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
            LocalTypematic.Rate = CLAMP(GlobalTypematic.Rate,
                                        DeviceInfo->Keyboard.Attributes.KeyRepeatMinimum.Rate,
                                        DeviceInfo->Keyboard.Attributes.KeyRepeatMaximum.Rate);
            LocalTypematic.Delay = CLAMP(GlobalTypematic.Delay,
                                         DeviceInfo->Keyboard.Attributes.KeyRepeatMinimum.Delay,
                                         DeviceInfo->Keyboard.Attributes.KeyRepeatMaximum.Delay);
            ZwDeviceIoControlFile(DeviceInfo->Handle,
                                  NULL,
                                  NULL,
                                  NULL,
                                  &Iosb,
                                  IOCTL_KEYBOARD_SET_TYPEMATIC,
                                  &LocalTypematic, sizeof(LocalTypematic),
                                  NULL, 0);
        }
    }
    ReleaseDeviceInfoListMutex();
}

/*
 * RawInputThreadMain
 *
 * Reads data from input devices and supports win32 timers
 */
VOID NTAPI
RawInputThreadMain(VOID)
{
    PINPUT_DEVICE_INFO DeviceInfo;
    NTSTATUS Status;
    //LARGE_INTEGER WaitTimeout;
    PVOID WaitObjects[4], pSignaledObject = NULL;
    KWAIT_BLOCK WaitBlockArray[RTL_NUMBER_OF(WaitObjects)];
    PVOID ShutdownEvent;
    HWINSTA hWinSta;
    PINPUT_DEVICE_INFO Mouse;
    PINPUT_DEVICE_INFO Keyboard;
    UNICODE_STRING LegacyMouseName = RTL_CONSTANT_STRING(L"\\Device\\PointerClass0");
    UNICODE_STRING LegacyKeyboardName = RTL_CONSTANT_STRING(L"\\Device\\KeyboardClass0");

    gDeviceListChangedEvent = ExAllocatePoolWithTag(NonPagedPool, sizeof(*gDeviceListChangedEvent), USERTAG_PNP);
    ASSERT(gDeviceListChangedEvent);
    KeInitializeEvent(gDeviceListChangedEvent, SynchronizationEvent, FALSE);

    gKeyboardUpdatesEvent = ExAllocatePoolWithTag(NonPagedPool, sizeof(*gKeyboardUpdatesEvent), USERTAG_PNP);
    ASSERT(gKeyboardUpdatesEvent);
    KeInitializeEvent(gKeyboardUpdatesEvent, SynchronizationEvent, FALSE);

    //WaitTimeout.QuadPart = (LONGLONG)(-10000000);

    ptiRawInput = GetW32ThreadInfo();
    TRACE("Raw Input Thread %p\n", ptiRawInput);

    KeSetPriorityThread(&PsGetCurrentThread()->Tcb,
                        LOW_REALTIME_PRIORITY + 3);

    Status = ObOpenObjectByPointer(InputWindowStation,
                                   0,
                                   NULL,
                                   MAXIMUM_ALLOWED,
                                   ExWindowStationObjectType,
                                   UserMode,
                                   (PHANDLE)&hWinSta);
    if (NT_SUCCESS(Status))
    {
        UserSetProcessWindowStation(hWinSta);
    }
    else
    {
        ASSERT(FALSE);
        /* Failed to open the interactive winsta! What now? */
    }

    gpDeviceInfoListMutex = ExAllocatePoolWithTag(NonPagedPool, sizeof(*gpDeviceInfoListMutex), USERTAG_SYSTEM);
    ASSERT(gpDeviceInfoListMutex);
    Status = ExInitializeResourceLite(gpDeviceInfoListMutex);
    ASSERT(NT_SUCCESS(Status));

    Mouse = CreateInputDevice(RIM_TYPEMOUSE, &LegacyMouseName);
    ASSERT(Mouse);
    Keyboard = CreateInputDevice(RIM_TYPEKEYBOARD, &LegacyKeyboardName);
    ASSERT(Keyboard);

    UserEnterExclusive();
    StartTheTimers();
    UserLeave();

    PoRequestShutdownEvent(&ShutdownEvent);
    for (;;)
    {
        /* Reset WaitHandles array */
        WaitObjects[0] = ShutdownEvent;
        WaitObjects[1] = MasterTimer;
        WaitObjects[2] = gDeviceListChangedEvent;
        WaitObjects[3] = gKeyboardUpdatesEvent;

        Status = KeWaitForMultipleObjects(RTL_NUMBER_OF(WaitObjects),
                                          WaitObjects,
                                          WaitAny,
                                          UserRequest,
                                          KernelMode,
                                          TRUE,
                                          NULL,//&WaitTimeout,
                                          WaitBlockArray);

        if ((Status >= STATUS_WAIT_0) &&
            (Status < (STATUS_WAIT_0 + RTL_NUMBER_OF(WaitObjects))))
        {
            /* Some device has finished reading */
            pSignaledObject = WaitObjects[Status - STATUS_WAIT_0];

            if (pSignaledObject == gDeviceListChangedEvent)
            {
                ProcessDeviceChanges();
            }
            else if (pSignaledObject == gKeyboardUpdatesEvent)
            {
                ProcessKeyboardUpdates();
            }
            else if (pSignaledObject == MasterTimer)
            {
                ProcessTimers();
            }
            else if (pSignaledObject == ShutdownEvent)
            {
                break;
            }
            else ASSERT(FALSE);
        }
    }

    for (;;)
    {
        AcquireDeviceInfoListMutex();
        DeviceInfo = gpInputDeviceInfo;
        if (DeviceInfo)
            gpInputDeviceInfo = DeviceInfo->pNextDeviceInfo;
        ReleaseDeviceInfoListMutex();

        if (!DeviceInfo)
            break;

        /* Not under the mutex, because that disables the APC of the read */
        CloseInputDevice(DeviceInfo);
        ExFreePoolWithTag(DeviceInfo, USERTAG_PNP);
    }

    ExDeleteResourceLite(gpDeviceInfoListMutex);
    ExFreePoolWithTag(gpDeviceInfoListMutex, USERTAG_SYSTEM);
    ExFreePoolWithTag(gDeviceListChangedEvent, USERTAG_PNP);
    ExFreePoolWithTag(gKeyboardUpdatesEvent, USERTAG_PNP);

    ERR("Raw Input Thread Exit!\n");
}

/*
 * InitInputImpl
 *
 * Inits input implementation
 */
CODE_SEG("INIT")
NTSTATUS
NTAPI
InitInputImpl(VOID)
{
    MasterTimer = ExAllocatePoolWithTag(NonPagedPool, sizeof(KTIMER), USERTAG_SYSTEM);
    if (!MasterTimer)
    {
        ERR("Failed to allocate memory\n");
        ASSERT(FALSE);
        return STATUS_UNSUCCESSFUL;
    }
    KeInitializeTimer(MasterTimer);

    return STATUS_SUCCESS;
}

BOOL FASTCALL
IntBlockInput(PTHREADINFO pti, BOOL BlockIt)
{
    PTHREADINFO OldBlock;
    ASSERT(pti);

    if(!pti->rpdesk || ((pti->TIF_flags & TIF_INCLEANUP) && BlockIt))
    {
        /*
         * Fail blocking if exiting the thread
         */

        return FALSE;
    }

    /*
     * FIXME: Check access rights of the window station
     *        e.g. services running in the service window station cannot block input
     */
    if(!ThreadHasInputAccess(pti) ||
       !IntIsActiveDesktop(pti->rpdesk))
    {
        EngSetLastError(ERROR_ACCESS_DENIED);
        return FALSE;
    }

    ASSERT(pti->rpdesk);
    OldBlock = pti->rpdesk->BlockInputThread;
    if(OldBlock)
    {
        if(OldBlock != pti)
        {
            EngSetLastError(ERROR_ACCESS_DENIED);
            return FALSE;
        }
        pti->rpdesk->BlockInputThread = (BlockIt ? pti : NULL);
        return OldBlock == NULL;
    }

    pti->rpdesk->BlockInputThread = (BlockIt ? pti : NULL);
    return OldBlock == NULL;
}

BOOL
APIENTRY
NtUserBlockInput(
    BOOL BlockIt)
{
    BOOL ret;

    TRACE("Enter NtUserBlockInput\n");
    UserEnterExclusive();

    ret = IntBlockInput(PsGetCurrentThreadWin32Thread(), BlockIt);

    UserLeave();
    TRACE("Leave NtUserBlockInput, ret=%i\n", ret);

    return ret;
}

BOOL
FASTCALL
IsRemoveAttachThread(PTHREADINFO pti)
{
    NTSTATUS Status;
    PATTACHINFO pai;
    BOOL Ret = TRUE;
    PTHREADINFO ptiFrom, ptiTo;

    do
    {
       ptiFrom = ptiTo = NULL;
       if (!gpai) return TRUE;

       pai = gpai; // Bottom of the list.

       do
       {
          if (pai->pti2 == pti)
          {
             ptiFrom = pai->pti1;
             ptiTo = pti;
             break;
          }
          if (pai->pti1 == pti)
          {
             ptiFrom = pti;
             ptiTo = pai->pti2;
             break;
          }
          pai = pai->paiNext;

       } while (pai);

       if (!pai) break;

       Status = UserAttachThreadInput(ptiFrom, ptiTo, FALSE);
       if (!NT_SUCCESS(Status)) Ret = FALSE;

    } while (Ret);

    return Ret;
}

/*
 * A thread that leaves a queue can still use it in a function that waits for a callback.
 * So it keeps its reference until it calls the system again without being in a callback.
 */
typedef struct _OLDQUEUE
{
    SINGLE_LIST_ENTRY ListEntry;
    PUSER_MESSAGE_QUEUE MessageQueue;
} OLDQUEUE, *POLDQUEUE;

VOID FASTCALL
UserFreeOldQueues(PTHREADINFO pti)
{
    while (pti->OldQueuesList.Next)
    {
        POLDQUEUE OldQueue = CONTAINING_RECORD(PopEntryList(&pti->OldQueuesList), OLDQUEUE, ListEntry);

        IntDereferenceMessageQueue(OldQueue->MessageQueue);
        ExFreePoolWithTag(OldQueue, USERTAG_ATTACHINFO);
    }
}

/* For the start of a system call */
VOID FASTCALL
UserReleaseOldQueues(VOID)
{
    PTHREADINFO pti = PsGetCurrentThreadWin32Thread();

    if (pti->OldQueuesList.Next && !pti->cCallbacks)
        UserFreeOldQueues(pti);
}

/* Moves a window of the thread from a member of the old queue to the same one of the new queue */
static VOID
IntMoveQueueWindow(PTHREADINFO pti, PWND *ppwndOld, PWND *ppwndNew)
{
    if (*ppwndOld && (*ppwndOld)->head.pti == pti)
    {
        if (!*ppwndNew)
            *ppwndNew = *ppwndOld;
        *ppwndOld = NULL;
    }
}

/*
 * Gives a thread another queue. The old queue must not keep pointers to the thread or to
 * its windows, because nobody removes them there when they are destroyed.
 */
static VOID
IntMoveThreadToQueue(PTHREADINFO pti, PUSER_MESSAGE_QUEUE NewQueue)
{
    PUSER_MESSAGE_QUEUE Queue = pti->MessageQueue;
    POLDQUEUE OldQueue;

    ASSERT(Queue != NewQueue);

    if (Queue->spwndCapture && Queue->spwndCapture->head.pti == pti && !NewQueue->spwndCapture)
    {
        NewQueue->QF_flags |= Queue->QF_flags & QF_CAPTURELOCKED;
        Queue->QF_flags &= ~QF_CAPTURELOCKED;
    }
    IntMoveQueueWindow(pti, &Queue->spwndCapture, &NewQueue->spwndCapture);
    IntMoveQueueWindow(pti, &Queue->spwndActive, &NewQueue->spwndActive);
    IntMoveQueueWindow(pti, &Queue->spwndFocus, &NewQueue->spwndFocus);
    IntMoveQueueWindow(pti, &Queue->spwndActivePrev, &NewQueue->spwndActivePrev);
    if (pti->hPrevRawInput)
    {
        UserFreeRawInput(Queue, pti->hPrevRawInput);
        pti->hPrevRawInput = NULL;
    }
    if (Queue->ptiSysLock == pti)
        Queue->ptiSysLock = NULL;

    /* The level of a queue is the sum of the levels of its threads */
    Queue->iCursorLevel -= pti->iCursorLevel;
    NewQueue->iCursorLevel += pti->iCursorLevel;

    IntReferenceMessageQueue(NewQueue);
    NewQueue->cThreads++;

    OldQueue = ExAllocatePoolWithTag(PagedPool, sizeof(*OldQueue), USERTAG_ATTACHINFO);
    if (OldQueue)
    {
        IntReferenceMessageQueue(Queue);
        OldQueue->MessageQueue = Queue;
        PushEntryList(&pti->OldQueuesList, &OldQueue->ListEntry);
    }

    if (Queue->cThreads == 1)
    {
        MsqDestroyMessageQueue(pti);
        /* The queue has given up its reference to the cursor */
        if (OldQueue)
            Queue->CursorObject = NULL;
    }
    else
    {
        Queue->cThreads--;
        IntDereferenceMessageQueue(Queue);
    }
    pti->MessageQueue = NewQueue;
}

static NTSTATUS
IntAttachThreadInput(PTHREADINFO ptiFrom, PTHREADINFO ptiTo)
{
    PUSER_MESSAGE_QUEUE OldQueue = ptiFrom->MessageQueue, NewQueue = ptiTo->MessageQueue;
    PCURICON_OBJECT CurIcon;
    PATTACHINFO pai;

    pai = ExAllocatePoolWithTag(PagedPool, sizeof(ATTACHINFO), USERTAG_ATTACHINFO);
    if (!pai) return STATUS_NO_MEMORY;

    pai->paiNext = gpai;
    pai->pti1 = ptiFrom;
    pai->pti2 = ptiTo;
    gpai = pai;
    paiCount++;
    TRACE("Attach Allocated! ptiFrom 0x%p  ptiTo 0x%p paiCount %d\n",ptiFrom,ptiTo,paiCount);

    if (OldQueue == NewQueue)
    {
        TRACE("Attach Threads are already associated!\n");
        return STATUS_SUCCESS;
    }

    if (OldQueue == gpqForeground)
    {
        /* The windows of the foreground queue win */
        NewQueue->spwndActive = NULL;
        NewQueue->spwndFocus = NULL;
        NewQueue->spwndCapture = NULL;
        NewQueue->QF_flags &= ~QF_CAPTURELOCKED;
        NewQueue->CaretInfo = OldQueue->CaretInfo;
        IntSetFocusMessageQueue(NULL);
        IntSetFocusMessageQueue(NewQueue);
        gptiForeground = ptiTo;
    }

    // Pass cursor From if To is null. Pass test_SetCursor parent_id == current pti ID.
    CurIcon = OldQueue->CursorObject;
    if (CurIcon && !NewQueue->CursorObject && !UserObjectInDestroy(UserHMGetHandle(CurIcon)))
    {
        UserReferenceObject(CurIcon);
        NewQueue->CursorObject = CurIcon;
    }

    /* All threads that share the queue come along */
    for (pai = gpai; pai; pai = pai->paiNext)
    {
        if (pai->pti1->MessageQueue == OldQueue)
            IntMoveThreadToQueue(pai->pti1, NewQueue);
        if (pai->pti2->MessageQueue == OldQueue)
            IntMoveThreadToQueue(pai->pti2, NewQueue);
    }
    ASSERT(ptiFrom->MessageQueue == NewQueue);
    return STATUS_SUCCESS;
}

static NTSTATUS
IntDetachThreadInput(PTHREADINFO ptiFrom, PTHREADINFO ptiTo)
{
    PUSER_MESSAGE_QUEUE Queue = ptiTo->MessageQueue, NewQueue = NULL;
    /* Stands for the new queue while we look for the threads that go there */
    PUSER_MESSAGE_QUEUE Marker = (PUSER_MESSAGE_QUEUE)&gpai;
    PATTACHINFO pai, *ppai;
    BOOL bAgain, bConnected;
    UINT i;

    /* Search list and remove if found or return false. */
    for (ppai = &gpai; *ppai != NULL; ppai = &(*ppai)->paiNext)
    {
        if ((*ppai)->pti2 == ptiTo && (*ppai)->pti1 == ptiFrom)
            break;
    }
    pai = *ppai;
    if (!pai) return STATUS_INVALID_PARAMETER;

    ASSERT(ptiFrom->MessageQueue == Queue);
    *ppai = pai->paiNext;

    /* The threads that are still attached to ptiFrom go with it, unless ptiTo is one of them */
    ptiFrom->MessageQueue = Marker;
    do
    {
        PATTACHINFO paiOther;

        bAgain = FALSE;
        for (paiOther = gpai; paiOther; paiOther = paiOther->paiNext)
        {
            if ((paiOther->pti1->MessageQueue == Marker) != (paiOther->pti2->MessageQueue == Marker))
            {
                paiOther->pti1->MessageQueue = paiOther->pti2->MessageQueue = Marker;
                bAgain = TRUE;
            }
        }
    } while (bAgain);

    bConnected = (ptiTo->MessageQueue == Marker);
    if (!bConnected)
        NewQueue = MsqCreateMessageQueue(ptiFrom);

    for (ppai = &gpai, i = 0; ; ++i)
    {
        PTHREADINFO pti;

        if (i == 0)
        {
            pti = ptiFrom;
        }
        else
        {
            if (!*ppai)
                break;
            pti = (i & 1) ? (*ppai)->pti1 : (*ppai)->pti2;
            if (!(i & 1))
                ppai = &(*ppai)->paiNext;
        }
        if (pti->MessageQueue != Marker)
            continue;
        pti->MessageQueue = Queue;
        if (NewQueue)
            IntMoveThreadToQueue(pti, NewQueue);
    }

    if (!bConnected && !NewQueue)
    {
        /* They stay attached */
        pai->paiNext = gpai;
        gpai = pai;
        return STATUS_NO_MEMORY;
    }

    ExFreePoolWithTag(pai, USERTAG_ATTACHINFO);
    paiCount--;
    TRACE("Attach Free! ptiFrom 0x%p  ptiTo 0x%p paiCount %d\n",ptiFrom,ptiTo,paiCount);

    if (bConnected)
        return STATUS_SUCCESS;

    /* The new queue was created with ptiFrom as its thread, who was then counted again */
    NewQueue->cThreads--;
    IntDereferenceMessageQueue(NewQueue);

    if (Queue->ptiMouse->MessageQueue != Queue)
        Queue->ptiMouse = ptiTo;
    if (Queue->ptiKeyboard->MessageQueue != Queue)
        Queue->ptiKeyboard = ptiTo;
    if (gptiForeground && gptiForeground->MessageQueue == NewQueue && gpqForeground == Queue)
    {
        // MessageQueue foreground is set so switch threads.
        gptiForeground = ptiTo;
    }
    return STATUS_SUCCESS;
}

NTSTATUS FASTCALL
UserAttachThreadInput(PTHREADINFO ptiFrom, PTHREADINFO ptiTo, BOOL fAttach)
{
    MSG msg;
    NTSTATUS Status;

    /* Can not be the same thread. */
    if (ptiFrom == ptiTo) return STATUS_INVALID_PARAMETER;

    /* Do not attach to system threads or between different desktops. */
    if (fAttach &&
        (ptiFrom->TIF_flags & TIF_DONTATTACHQUEUE ||
         ptiTo->TIF_flags & TIF_DONTATTACHQUEUE ||
         ptiFrom->rpdesk != ptiTo->rpdesk))
        return STATUS_ACCESS_DENIED;

    /* MSDN Note:
       Keyboard and mouse events received by both threads are processed by the thread specified by the idAttachTo.
     */

    Status = fAttach ? IntAttachThreadInput(ptiFrom, ptiTo) : IntDetachThreadInput(ptiFrom, ptiTo);
    if (!NT_SUCCESS(Status))
        return Status;

    /* Note that key state, which can be ascertained by calls to the GetKeyState
       or GetKeyboardState function, is reset after a call to AttachThreadInput.
       ATM which one?
     */
    RtlCopyMemory(ptiTo->MessageQueue->afKeyState, gafAsyncKeyState, sizeof(gafAsyncKeyState));

    ptiTo->MessageQueue->msgDblClk.message = 0;

    /* Generate mouse move message */
    msg.message = WM_MOUSEMOVE;
    msg.wParam = UserGetMouseButtonsState();
    msg.lParam = MAKELPARAM(gpsi->ptCursor.x, gpsi->ptCursor.y);
    msg.pt = gpsi->ptCursor;
    co_MsqInsertMouseMessage(&msg, 0, 0, FALSE); /* Not input: no WH_MOUSE_LL */

    return STATUS_SUCCESS;
}

BOOL
APIENTRY
NtUserAttachThreadInput(
    IN DWORD idAttach,
    IN DWORD idAttachTo,
    IN BOOL fAttach)
{
  NTSTATUS Status;
  PTHREADINFO pti, ptiTo;
  BOOL Ret = FALSE;

  UserEnterExclusive();
  TRACE("Enter NtUserAttachThreadInput %s\n",(fAttach ? "TRUE" : "FALSE" ));
  UserReleaseOldQueues();

  pti = IntTID2PTI(UlongToHandle(idAttach));
  ptiTo = IntTID2PTI(UlongToHandle(idAttachTo));

  if ( !pti || !ptiTo )
  {
     TRACE("AttachThreadInput pti or ptiTo NULL.\n");
     EngSetLastError(ERROR_INVALID_PARAMETER);
     goto Exit;
  }

  Status = UserAttachThreadInput( pti, ptiTo, fAttach);
  if (!NT_SUCCESS(Status))
  {
     TRACE("AttachThreadInput Error Status 0x%x. \n",Status);
     EngSetLastError(RtlNtStatusToDosError(Status));
  }
  else Ret = TRUE;

Exit:
  TRACE("Leave NtUserAttachThreadInput, ret=%d\n",Ret);
  UserLeave();
  return Ret;
}

/*
 * NtUserSendInput
 *
 * Generates input events from software
 */
UINT
APIENTRY
NtUserSendInput(
    UINT nInputs,
    LPINPUT pInput,
    INT cbSize)
{
    PTHREADINFO pti;
    UINT uRet = 0;

    TRACE("Enter NtUserSendInput\n");
    UserEnterExclusive();

    pti = PsGetCurrentThreadWin32Thread();
    ASSERT(pti);

    if (!pti->rpdesk)
    {
        goto cleanup;
    }

    if (!nInputs || !pInput || cbSize != sizeof(INPUT))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        goto cleanup;
    }

    /*
     * FIXME: Check access rights of the window station
     *        e.g. services running in the service window station cannot block input
     */
    if (!ThreadHasInputAccess(pti) ||
        !IntIsActiveDesktop(pti->rpdesk))
    {
        EngSetLastError(ERROR_ACCESS_DENIED);
        goto cleanup;
    }

    while (nInputs--)
    {
        INPUT SafeInput;
        NTSTATUS Status;

        Status = MmCopyFromCaller(&SafeInput, pInput++, sizeof(INPUT));
        if (!NT_SUCCESS(Status))
        {
            SetLastNtError(Status);
            goto cleanup;
        }

        switch (SafeInput.type)
        {
            case INPUT_MOUSE:
                if (UserSendMouseInput(&SafeInput.mi, TRUE))
                    uRet++;
                break;
            case INPUT_KEYBOARD:
                if (UserSendKeyboardInput(&SafeInput.ki, TRUE))
                    uRet++;
                break;
            case INPUT_HARDWARE:
                FIXME("INPUT_HARDWARE not supported!\n");
                EngSetLastError(ERROR_CALL_NOT_IMPLEMENTED);
                uRet = 0;
                goto cleanup;
            default:
                ERR("SendInput(): Invalid input type: 0x%x\n", SafeInput.type);
                uRet++;
                break;
        }
    }

cleanup:
    TRACE("Leave NtUserSendInput, ret=%u\n", uRet);
    UserLeave();
    return uRet;
}

/* EOF */
