/*
 * COPYRIGHT:        See COPYING in the top level directory
 * PROJECT:          ReactOS kernel
 * PURPOSE:          Video initialization and display settings
 * FILE:             win32ss/user/ntuser/display.c
 * PROGRAMER:        Timo Kreuzer (timo.kreuzer@reactos.org)
 */

#include <win32k.h>
DBG_DEFAULT_CHANNEL(UserDisplay);

BOOL gbBaseVideo = FALSE;
static PPROCESSINFO gpFullscreen = NULL;

static const PWCHAR KEY_VIDEO = L"\\Registry\\Machine\\HARDWARE\\DEVICEMAP\\VIDEO";

VOID
RegWriteDisplaySettings(HKEY hkey, PDEVMODEW pdm)
{
    RegWriteDWORD(hkey, L"DefaultSettings.BitsPerPel", pdm->dmBitsPerPel);
    RegWriteDWORD(hkey, L"DefaultSettings.XResolution", pdm->dmPelsWidth);
    RegWriteDWORD(hkey, L"DefaultSettings.YResolution", pdm->dmPelsHeight);
    RegWriteDWORD(hkey, L"DefaultSettings.Flags", pdm->dmDisplayFlags);
    RegWriteDWORD(hkey, L"DefaultSettings.VRefresh", pdm->dmDisplayFrequency);
    RegWriteDWORD(hkey, L"DefaultSettings.XPanning", pdm->dmPanningWidth);
    RegWriteDWORD(hkey, L"DefaultSettings.YPanning", pdm->dmPanningHeight);
    RegWriteDWORD(hkey, L"DefaultSettings.Orientation", pdm->dmDisplayOrientation);
    RegWriteDWORD(hkey, L"DefaultSettings.FixedOutput", pdm->dmDisplayFixedOutput);
}

/* Where the caller puts a display on the desktop, if it says so. The mode
 * found for its devmode has no position. */
static
VOID
RegWriteDisplayPosition(HKEY hkey, const DEVMODEW *pdm)
{
    if (pdm->dmFields & DM_POSITION)
    {
        RegWriteDWORD(hkey, L"Attach.RelativeX", pdm->dmPosition.x);
        RegWriteDWORD(hkey, L"Attach.RelativeY", pdm->dmPosition.y);
    }
}

VOID
RegReadDisplaySettings(HKEY hkey, PDEVMODEW pdm)
{
    DWORD dwValue;

    /* Zero out the structure */
    RtlZeroMemory(pdm, sizeof(DEVMODEW));

/* Helper macro */
#define READ(field, str, flag) \
    if (RegReadDWORD(hkey, L##str, &dwValue)) \
    { \
        pdm->field = dwValue; \
        pdm->dmFields |= flag; \
    }

    /* Read all present settings */
    READ(dmBitsPerPel, "DefaultSettings.BitsPerPel", DM_BITSPERPEL);
    READ(dmPelsWidth, "DefaultSettings.XResolution", DM_PELSWIDTH);
    READ(dmPelsHeight, "DefaultSettings.YResolution", DM_PELSHEIGHT);
    READ(dmDisplayFlags, "DefaultSettings.Flags", DM_DISPLAYFLAGS);
    READ(dmDisplayFrequency, "DefaultSettings.VRefresh", DM_DISPLAYFREQUENCY);
    READ(dmPanningWidth, "DefaultSettings.XPanning", DM_PANNINGWIDTH);
    READ(dmPanningHeight, "DefaultSettings.YPanning", DM_PANNINGHEIGHT);
    READ(dmDisplayOrientation, "DefaultSettings.Orientation", DM_DISPLAYORIENTATION);
    READ(dmDisplayFixedOutput, "DefaultSettings.FixedOutput", DM_DISPLAYFIXEDOUTPUT);
    READ(dmPosition.x, "Attach.RelativeX", DM_POSITION);
    READ(dmPosition.y, "Attach.RelativeY", DM_POSITION);
}

PGRAPHICS_DEVICE
NTAPI
InitDisplayDriver(
    IN PWSTR pwszDeviceName,
    IN PWSTR pwszRegKey)
{
    PGRAPHICS_DEVICE pGraphicsDevice;
    UNICODE_STRING ustrDeviceName, ustrDisplayDrivers, ustrDescription;
    NTSTATUS Status;
    WCHAR awcBuffer[128];
    ULONG cbSize;
    HKEY hkey;
    DWORD dwVga;

    TRACE("InitDisplayDriver(%S, %S);\n",
          pwszDeviceName, pwszRegKey);

    /* Open the driver's registry key */
    Status = RegOpenKey(pwszRegKey, &hkey);
    if (!NT_SUCCESS(Status))
    {
        ERR("Failed to open registry key: %ls\n", pwszRegKey);
        return NULL;
    }

    /* Query the diplay drivers */
    cbSize = sizeof(awcBuffer) - 10;
    Status = RegQueryValue(hkey,
                           L"InstalledDisplayDrivers",
                           REG_MULTI_SZ,
                           awcBuffer,
                           &cbSize);
    if (!NT_SUCCESS(Status))
    {
        ERR("Didn't find 'InstalledDisplayDrivers', status = 0x%lx\n", Status);
        ZwClose(hkey);
        return NULL;
    }

    /* Initialize the UNICODE_STRING */
    ustrDisplayDrivers.Buffer = awcBuffer;
    ustrDisplayDrivers.MaximumLength = (USHORT)cbSize;
    ustrDisplayDrivers.Length = (USHORT)cbSize;

    /* Set Buffer for description and size of remaining buffer */
    ustrDescription.Buffer = awcBuffer + (cbSize / sizeof(WCHAR));
    cbSize = sizeof(awcBuffer) - cbSize;

    /* Query the device string */
    Status = RegQueryValue(hkey,
                           L"Device Description",
                           REG_SZ,
                           ustrDescription.Buffer,
                           &cbSize);
    if (NT_SUCCESS(Status))
    {
        ustrDescription.MaximumLength = (USHORT)cbSize;
        ustrDescription.Length = (USHORT)cbSize;
    }
    else
    {
        RtlInitUnicodeString(&ustrDescription, L"<unknown>");
    }

    /* Query if this is a VGA compatible driver */
    cbSize = sizeof(DWORD);
    Status = RegQueryValue(hkey, L"VgaCompatible", REG_DWORD, &dwVga, &cbSize);
    if (!NT_SUCCESS(Status)) dwVga = 0;

    /* Close the registry key */
    ZwClose(hkey);

    /* Register the device with GDI */
    RtlInitUnicodeString(&ustrDeviceName, pwszDeviceName);
    pGraphicsDevice = EngpRegisterGraphicsDevice(&ustrDeviceName,
                                                 &ustrDisplayDrivers,
                                                 &ustrDescription);
    if (pGraphicsDevice && dwVga)
    {
        pGraphicsDevice->StateFlags |= DISPLAY_DEVICE_VGA_COMPATIBLE;
    }

    return pGraphicsDevice;
}

NTSTATUS
NTAPI
InitVideo(VOID)
{
    NTSTATUS Status;
    HKEY hkey;

    TRACE("----------------------------- InitVideo() -------------------------------\n");

    /* Check if VGA mode is requested, by finding the special volatile key created by VIDEOPRT */
    Status = RegOpenKey(L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\GraphicsDrivers\\BaseVideo", &hkey);
    if (NT_SUCCESS(Status))
        ZwClose(hkey);
    gbBaseVideo = NT_SUCCESS(Status);
    if (gbBaseVideo)
        ERR("VGA mode requested.\n");

    /* Initialize all display devices */
    Status = EngpUpdateGraphicsDeviceList();
    if (!NT_SUCCESS(Status))
        return Status;

    InitSysParams();

    return STATUS_SUCCESS;
}

VOID
UserRefreshDisplay(IN PPDEVOBJ ppdev)
{
    ULONG_PTR ulResult;
    // PVOID pvOldCursor;

    // TODO: Re-enable the cursor reset code once this function becomes called
    // from within a Win32 thread... Indeed UserSetCursor() requires this, but
    // at the moment this function is directly called from a separate thread
    // from within videoprt, instead of by a separate win32k system thread.

    if (!ppdev)
        return;

    /* A mode switch is done under the user lock, as by ChangeDisplaySettings */
    UserEnterExclusive();
    PDEVOBJ_vReference(ppdev);

    /* Remove mouse pointer */
    // pvOldCursor = UserSetCursor(NULL, TRUE);

    if (ppdev->flFlags & PDEV_META_DEVICE)
    {
        ULONG i;

        /* Set the current mode of every display again. The desktop surface
         * keeps its size and shows on them when it is drawn next. */
        for (i = 0; i < gpmdev->cDev; i++)
        {
            ulResult = PDEVOBJ_bSwitchMode(gpmdev->dev[i].ppdev, gpmdev->dev[i].ppdev->pdmwDev);
            ASSERT(ulResult);
        }
    }
    else
    {
        /* Do the mode switch -- Use the actual same current mode */
        ulResult = PDEVOBJ_bSwitchMode(ppdev, ppdev->pdmwDev);
        ASSERT(ulResult);
    }

    /* Restore mouse pointer, no hooks called */
    // pvOldCursor = UserSetCursor(pvOldCursor, TRUE);
    // ASSERT(pvOldCursor == NULL);

    /* Whatever user mode cached about the displays is stale now */
    EngpBumpDisplayUniqueness();

    /* Update the system metrics */
    InitMetrics();

    /* Set new size of the monitor */
    // UserUpdateMonitorSize((HDEV)ppdev);

    //co_IntShowDesktop(pdesk, ppdev->gdiinfo.ulHorzRes, ppdev->gdiinfo.ulVertRes);
    UserRedrawDesktop();

    PDEVOBJ_vRelease(ppdev);
    UserLeave();
}

NTSTATUS
NTAPI
UserEnumDisplayDevices(
    PUNICODE_STRING pustrDevice,
    DWORD iDevNum,
    PDISPLAY_DEVICEW pdispdev,
    DWORD dwFlags)
{
    PGRAPHICS_DEVICE pGraphicsDevice;
    PDEVICE_OBJECT pdo;
    PWCHAR pHardwareId;
    ULONG cbSize, dwLength;
    HKEY hkey;
    NTSTATUS Status;

    if (!pustrDevice)
    {
        /* Check if some devices have been added since last time */
        EngpUpdateGraphicsDeviceList();
    }

    /* Ask gdi for the GRAPHICS_DEVICE */
    pGraphicsDevice = EngpFindGraphicsDevice(pustrDevice, iDevNum);
    if (!pGraphicsDevice)
    {
        /* No device found */
        if (iDevNum == 0)
            ERR("No GRAPHICS_DEVICE found for '%wZ', iDevNum %lu\n", pustrDevice, iDevNum);
        else
            TRACE("No GRAPHICS_DEVICE found for '%wZ', iDevNum %lu\n", pustrDevice, iDevNum);
        return STATUS_UNSUCCESSFUL;
    }

    if (!pustrDevice)
    {
        pdo = pGraphicsDevice->PhysDeviceHandle;
    }
    else
    {
        EngpUpdateMonitorDevices(pGraphicsDevice);
        if (iDevNum >= pGraphicsDevice->dwMonCnt)
        {
            TRACE("No monitor #%u for '%wZ'\n", iDevNum + 1, pustrDevice);
            return STATUS_UNSUCCESSFUL;
        }
        pdo = pGraphicsDevice->pvMonDev[iDevNum].pdo;
    }


    /* Open the device map registry key */
    Status = RegOpenKey(KEY_VIDEO, &hkey);
    if (!NT_SUCCESS(Status))
    {
        /* No device found */
        ERR("Could not open reg key\n");
        return STATUS_UNSUCCESSFUL;
    }

    /* Query the registry path */
    cbSize = sizeof(pdispdev->DeviceKey);
    RegQueryValue(hkey,
                  pGraphicsDevice->szNtDeviceName,
                  REG_SZ,
                  pdispdev->DeviceKey,
                  &cbSize);

    /* Close registry key */
    ZwClose(hkey);

    /* Copy device name, device string and StateFlags */
    if (!pustrDevice)
    {
        RtlStringCbCopyW(pdispdev->DeviceName, sizeof(pdispdev->DeviceName), pGraphicsDevice->szWinDeviceName);
        RtlStringCbCopyW(pdispdev->DeviceString, sizeof(pdispdev->DeviceString), pGraphicsDevice->pwszDescription);
        pdispdev->StateFlags = pGraphicsDevice->StateFlags;
    }
    else
    {
        _swprintf(pdispdev->DeviceName, L"%ws\\Monitor%u", pGraphicsDevice->szWinDeviceName, iDevNum);
        if (pdo)
        {
            Status = IoGetDeviceProperty(pdo,
                                         DevicePropertyDeviceDescription,
                                         sizeof(pdispdev->DeviceString),
                                         pdispdev->DeviceString,
                                         &dwLength);
            if (!NT_SUCCESS(Status))
                pdispdev->DeviceString[0] = UNICODE_NULL;
        }
        pdispdev->StateFlags = pGraphicsDevice->pvMonDev[iDevNum].flag;
    }
    pdispdev->DeviceID[0] = UNICODE_NULL;

    /* Fill in DeviceID */
    if (pdo != NULL)
    {
        Status = IoGetDeviceProperty(pdo,
                                     DevicePropertyHardwareID,
                                     0,
                                     NULL,
                                     &dwLength);

        if (Status == STATUS_BUFFER_TOO_SMALL)
        {
            pHardwareId = ExAllocatePoolWithTag(PagedPool,
                                                dwLength,
                                                USERTAG_DISPLAYINFO);
            if (!pHardwareId)
            {
                EngSetLastError(ERROR_NOT_ENOUGH_MEMORY);
                return STATUS_INSUFFICIENT_RESOURCES;
            }

            Status = IoGetDeviceProperty(pdo,
                                         DevicePropertyHardwareID,
                                         dwLength,
                                         pHardwareId,
                                         &dwLength);

            if (!NT_SUCCESS(Status))
            {
                ERR("IoGetDeviceProperty() failed with status 0x%08lx\n", Status);
            }
            else
            {
                /* For video adapters it should be the first Hardware ID
                 * which usually is the longest one and unique enough */
                RtlStringCbCopyW(pdispdev->DeviceID, sizeof(pdispdev->DeviceID), pHardwareId);

                if (pustrDevice)
                {
                    /* For monitors it should be the first Hardware ID,
                     * which we already have obtained above,
                     * concatenated with the unique driver registry key */

                    PWSTR pszDriverKey;

                    RtlStringCbCatW(pdispdev->DeviceID, sizeof(pdispdev->DeviceID), L"\\");

                    pszDriverKey = pdispdev->DeviceID + wcslen(pdispdev->DeviceID);
                    Status = IoGetDeviceProperty(pdo,
                                                 DevicePropertyDriverKeyName,
                                                 (ULONG)((pdispdev->DeviceID + ARRAYSIZE(pdispdev->DeviceID) - pszDriverKey) * sizeof(WCHAR)),
                                                 pszDriverKey,
                                                 &dwLength);

                    /* As on Windows, the key of a monitor is its driver key */
                    if (NT_SUCCESS(Status))
                    {
                        RtlStringCbCopyW(pdispdev->DeviceKey, sizeof(pdispdev->DeviceKey),
                                         L"\\Registry\\Machine\\System\\CurrentControlSet\\Control\\Class\\");
                        RtlStringCbCatW(pdispdev->DeviceKey, sizeof(pdispdev->DeviceKey), pszDriverKey);
                    }
                }

                TRACE("Hardware ID: %ls\n", pdispdev->DeviceID);
            }

            ExFreePoolWithTag(pHardwareId, USERTAG_DISPLAYINFO);
        }
        else
        {
            ERR("IoGetDeviceProperty() failed with status 0x%08lx\n", Status);
        }
    }

    return STATUS_SUCCESS;
}

//NTSTATUS
BOOL
NTAPI
NtUserEnumDisplayDevices(
    PUNICODE_STRING pustrDevice,
    DWORD iDevNum,
    PDISPLAY_DEVICEW pDisplayDevice,
    DWORD dwFlags)
{
    UNICODE_STRING ustrDevice;
    WCHAR awcDevice[CCHDEVICENAME];
    DISPLAY_DEVICEW dispdev;
    NTSTATUS Status;
    DWORD cb;

    TRACE("Enter NtUserEnumDisplayDevices(%p, %lu)\n",
          pustrDevice, iDevNum);

    RtlZeroMemory(&dispdev, sizeof(dispdev));
    dispdev.cb = sizeof(dispdev);

    if (pustrDevice)
    {
        /* Initialize destination string */
        RtlInitEmptyUnicodeString(&ustrDevice, awcDevice, sizeof(awcDevice));

        _SEH2_TRY
        {
            /* Read the UNICODE_STRING only once, the program can change it */
            UNICODE_STRING ustrUnsafe = ProbeForReadUnicodeString(pustrDevice);
            ProbeForRead(ustrUnsafe.Buffer, ustrUnsafe.Length, 1);

            /* Copy the string */
            RtlCopyUnicodeString(&ustrDevice, &ustrUnsafe);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
//            _SEH2_YIELD(return _SEH2_GetExceptionCode());
            _SEH2_YIELD(return NT_SUCCESS(_SEH2_GetExceptionCode()));
        }
        _SEH2_END

        if (ustrDevice.Length > 0)
            pustrDevice = &ustrDevice;
        else
            pustrDevice = NULL;
   }

    /* Acquire global USER lock */
    UserEnterShared();

    /* Call the internal function */
    Status = UserEnumDisplayDevices(pustrDevice, iDevNum, &dispdev, dwFlags);

    /* Release lock */
    UserLeave();

    /* On success copy data to caller */
    if (NT_SUCCESS(Status))
    {
        /* Enter SEH */
        _SEH2_TRY
        {
            /* First probe the cb field */
            ProbeForWrite(&pDisplayDevice->cb, sizeof(DWORD), 1);

            /* Check the buffer size. Read it only once, the program can change it. */
            cb = min(*(volatile DWORD *)&pDisplayDevice->cb, sizeof(dispdev));
            if (cb)
            {
                /* Probe the output buffer */
                ProbeForWrite(pDisplayDevice, cb, 1);

                /* Copy as much as the given buffer allows */
                dispdev.cb = cb;
                RtlCopyMemory(pDisplayDevice, &dispdev, cb);
            }
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END
    }

    TRACE("Leave NtUserEnumDisplayDevices, Status = 0x%lx\n", Status);
    /* Return the result */
//    return Status;
    return NT_SUCCESS(Status); // FIXME
}

NTSTATUS
NTAPI
UserEnumCurrentDisplaySettings(
    PUNICODE_STRING pustrDevice,
    PDEVMODEW *ppdm)
{
    PPDEVOBJ ppdev;

    /* Get the PDEV for the device */
    ppdev = EngpGetDisplayPDEV(pustrDevice);
    if (!ppdev)
    {
        /* No device found */
        ERR("No PDEV found!\n");
        return STATUS_INVALID_PARAMETER_1;
    }

    *ppdm = ppdev->pdmwDev;
    PDEVOBJ_vRelease(ppdev);

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
UserEnumDisplaySettings(
   PUNICODE_STRING pustrDevice,
   DWORD iModeNum,
   LPDEVMODEW *ppdm,
   DWORD dwFlags)
{
    PGRAPHICS_DEVICE pGraphicsDevice;
    PDEVMODEENTRY pdmentry;
    ULONG i, iFoundMode;
    PPDEVOBJ ppdev;

    TRACE("Enter UserEnumDisplaySettings('%wZ', %lu)\n",
          pustrDevice, iModeNum);

    /* Ask GDI for the GRAPHICS_DEVICE */
    pGraphicsDevice = EngpFindGraphicsDevice(pustrDevice, 0);
    if (!pGraphicsDevice)
    {
        /* No device found */
        ERR("No device found!\n");
        return STATUS_INVALID_PARAMETER_1;
    }

    /* let's politely ask the driver for an updated mode list,
       just in case there's something new in there (vbox). A display
       that is not on the desktop has no PDEV: as on Windows, its modes
       are still the ones of its device */
    ppdev = EngpGetDisplayPDEV(pustrDevice);
    if (ppdev)
    {
        PDEVOBJ_vRefreshModeList(ppdev);
        PDEVOBJ_vRelease(ppdev);
    }

    iFoundMode = 0;
    for (i = 0; i < pGraphicsDevice->cDevModes; i++)
    {
        pdmentry = &pGraphicsDevice->pDevModeList[i];

        /* FIXME: Consider EDS_RAWMODE */
#if 0
        if ((!(dwFlags & EDS_RAWMODE) && (pdmentry->dwFlags & 1)) ||!
            (dwFlags & EDS_RAWMODE))
#endif
        {
            /* Is this the one we want? */
            if (iFoundMode == iModeNum)
            {
                *ppdm = pdmentry->pdm;
                return STATUS_SUCCESS;
            }

            /* Increment number of found modes */
            iFoundMode++;
        }
    }

    /* Nothing was found */
    return STATUS_INVALID_PARAMETER_2;
}

NTSTATUS
NTAPI
UserOpenDisplaySettingsKey(
    OUT PHKEY phkey,
    IN PUNICODE_STRING pustrDevice,
    IN BOOL bGlobal)
{
    PGRAPHICS_DEVICE pGraphicsDevice;
    HKEY hkey;

    /* The key of the adapter, not of its monitor */
    pGraphicsDevice = EngpFindGraphicsDevice(pustrDevice, 0);
    if (!pGraphicsDevice)
        return STATUS_UNSUCCESSFUL;

    if (bGlobal)
    {
        // FIXME: Need to fix the registry key somehow
    }

    /* Open the registry key */
    hkey = EngpGetRegistryHandleFromDeviceMap(pGraphicsDevice);
    if (!hkey)
        return STATUS_UNSUCCESSFUL;

    *phkey = hkey;

    return STATUS_SUCCESS;
}

NTSTATUS
NTAPI
UserEnumRegistryDisplaySettings(
    IN PUNICODE_STRING pustrDevice,
    OUT LPDEVMODEW pdm)
{
    HKEY hkey;
    NTSTATUS Status = UserOpenDisplaySettingsKey(&hkey, pustrDevice, 0);
    if(NT_SUCCESS(Status))
    {
        RegReadDisplaySettings(hkey, pdm);
        ZwClose(hkey);
        return STATUS_SUCCESS;
    }
    return Status;
}

NTSTATUS
APIENTRY
NtUserEnumDisplaySettings(
    IN PUNICODE_STRING pustrDevice,
    IN DWORD iModeNum,
    OUT LPDEVMODEW lpDevMode,
    IN DWORD dwFlags)
{
    UNICODE_STRING ustrDeviceUser;
    UNICODE_STRING ustrDevice;
    WCHAR awcDevice[CCHDEVICENAME];
    NTSTATUS Status;
    ULONG cbSize, cbExtra;
    DEVMODEW dmReg, dmOut, *pdm;

    TRACE("Enter NtUserEnumDisplaySettings(%wZ, %lu, %p, 0x%lx)\n",
          pustrDevice, iModeNum, lpDevMode, dwFlags);

    _SEH2_TRY
    {
        ProbeForRead(lpDevMode, sizeof(DEVMODEW), sizeof(UCHAR));

        cbSize = lpDevMode->dmSize;
        cbExtra = lpDevMode->dmDriverExtra;

        ProbeForWrite(lpDevMode, cbSize + cbExtra, sizeof(UCHAR));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        _SEH2_YIELD(return _SEH2_GetExceptionCode());
    }
    _SEH2_END;

    if (cbSize != sizeof(DEVMODEW))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    if (pustrDevice)
    {
        /* Initialize destination string */
        RtlInitEmptyUnicodeString(&ustrDevice, awcDevice, sizeof(awcDevice));

        _SEH2_TRY
        {
            /* Probe the UNICODE_STRING and the buffer */
            ustrDeviceUser = ProbeForReadUnicodeString(pustrDevice);

            if (!ustrDeviceUser.Length || !ustrDeviceUser.Buffer)
                ExRaiseStatus(STATUS_NO_MEMORY);

            ProbeForRead(ustrDeviceUser.Buffer,
                         ustrDeviceUser.Length,
                         sizeof(UCHAR));

            /* Copy the string */
            RtlCopyUnicodeString(&ustrDevice, &ustrDeviceUser);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            _SEH2_YIELD(return STATUS_INVALID_PARAMETER_1);
        }
        _SEH2_END;

        pustrDevice = &ustrDevice;
    }

    /* Acquire global USER lock */
    UserEnterShared();

    if (iModeNum == ENUM_REGISTRY_SETTINGS)
    {
        /* Get the registry settings */
        Status = UserEnumRegistryDisplaySettings(pustrDevice, &dmReg);
        pdm = &dmReg;
        pdm->dmSize = sizeof(DEVMODEW);
    }
    else if (iModeNum == ENUM_CURRENT_SETTINGS)
    {
        /* Get the current settings */
        Status = UserEnumCurrentDisplaySettings(pustrDevice, &pdm);
        if (!NT_SUCCESS(Status) && pustrDevice && EngpFindGraphicsDevice(pustrDevice, 0))
        {
            /* As on Windows, a display that is not on the desktop has a
             * current mode without a size, at its saved place */
            Status = UserEnumRegistryDisplaySettings(pustrDevice, &dmReg);
            pdm = &dmReg;
            pdm->dmSize = sizeof(DEVMODEW);
            pdm->dmPelsWidth = pdm->dmPelsHeight = 0;
            pdm->dmFields |= DM_PELSWIDTH | DM_PELSHEIGHT | DM_POSITION;
        }
    }
    else
    {
        /* Get specified settings */
        Status = UserEnumDisplaySettings(pustrDevice, iModeNum, &pdm, dwFlags);
    }

    if (NT_SUCCESS(Status))
    {
        /* Every display mode has an orientation; the current one also
         * has the position of its monitor on the desktop */
        RtlZeroMemory(&dmOut, sizeof(dmOut));
        RtlCopyMemory(&dmOut, pdm, min(pdm->dmSize, sizeof(dmOut)));
        if (!(dmOut.dmFields & DM_DISPLAYORIENTATION))
        {
            dmOut.dmFields |= DM_DISPLAYORIENTATION;
            dmOut.dmDisplayOrientation = DMDO_DEFAULT;
        }
        if (!(dmOut.dmFields & DM_DISPLAYFIXEDOUTPUT))
        {
            dmOut.dmFields |= DM_DISPLAYFIXEDOUTPUT;
            dmOut.dmDisplayFixedOutput = DMDFO_DEFAULT;
        }
        if (iModeNum == ENUM_CURRENT_SETTINGS)
        {
            PPDEVOBJ ppdev = EngpGetDisplayPDEV(pustrDevice);

            if (ppdev)
            {
                PMONITOR pMonitor;

                /* The monitor is attached to the global PDEV of the
                 * devices it shows */
                if (UserGetMonitorOrigin((HDEV)ppdev, &dmOut.dmPosition))
                {
                    dmOut.dmFields |= DM_POSITION;
                }
                else if ((pMonitor = UserGetPrimaryMonitor()))
                {
                    dmOut.dmPosition.x = pMonitor->rcMonitor.left;
                    dmOut.dmPosition.y = pMonitor->rcMonitor.top;
                    dmOut.dmFields |= DM_POSITION;
                }
                PDEVOBJ_vRelease(ppdev);
            }
        }
    }

    /* Release lock */
    UserLeave();

    /* Did we succeed? */
    if (NT_SUCCESS(Status))
    {
        /* Copy some information back */
        _SEH2_TRY
        {
            /* Output what we got */
            RtlCopyMemory(lpDevMode, &dmOut, min(cbSize, pdm->dmSize));

            /* Output private/extra driver data */
            if (cbExtra > 0 && pdm->dmDriverExtra > 0)
            {
                RtlCopyMemory((PCHAR)lpDevMode + cbSize,
                              (PCHAR)pdm + pdm->dmSize,
                              min(cbExtra, pdm->dmDriverExtra));
            }
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }

    return Status;
}

VOID
UserUpdateFullscreen(
    DWORD flags)
{
    if (flags & CDS_FULLSCREEN)
        gpFullscreen = gptiCurrent->ppi;
    else
        gpFullscreen = NULL;
}

/**
 * @brief
 * Updates the SERVERINFO after a mode change. It describes the primary
 * display, which the desktop is drawn on: taking the values of a secondary
 * display would size the desktop beyond the primary surface.
 */
static
VOID
UserpUpdateDisplayMetrics(VOID)
{
    PPDEVOBJ ppdevPrimary = gpmdev->ppdevGlobal;
    TEXTMETRICW tmw;

    gpsi->dmLogPixels = ppdevPrimary->gdiinfo.ulLogPixelsY;
    gpsi->Planes      = ppdevPrimary->gdiinfo.cPlanes;
    gpsi->BitsPixel   = ppdevPrimary->gdiinfo.cBitsPixel;
    gpsi->BitCount    = gpsi->Planes * gpsi->BitsPixel;
    gpsi->aiSysMet[SM_CXSCREEN] = ppdevPrimary->gdiinfo.ulHorzRes;
    gpsi->aiSysMet[SM_CYSCREEN] = ppdevPrimary->gdiinfo.ulVertRes;
    if (ppdevPrimary->gdiinfo.flRaster & RC_PALETTE)
    {
        gpsi->PUSIFlags |= PUSIF_PALETTEDISPLAY;
    }
    else
    {
        gpsi->PUSIFlags &= ~PUSIF_PALETTEDISPLAY;
    }
    // Font is realized and this dc was previously set to internal DC_ATTR.
    gpsi->cxSysFontChar = IntGetCharDimensions(hSystemBM, &tmw, (DWORD*)&gpsi->cySysFontChar);
    gpsi->tmSysFont     = tmw;
}

/**
 * @brief
 * Tells the windows that the display settings changed, and redraws the
 * desktop. Also after a failed change: the display may have been left in a
 * bad state.
 */
static
VOID
UserpBroadcastDisplayChange(
    _In_ DWORD flags,
    _In_ WORD OrigBC)
{
    ULONG_PTR ulResult;

    /* Remove all cursor clipping */
    UserClipCursor(NULL);

    //pdesk = IntGetActiveDesktop();
    //IntHideDesktop(pdesk);

    /* Send WM_DISPLAYCHANGE to all toplevel windows */
    co_IntSendMessageTimeout( HWND_BROADCAST,
                              WM_DISPLAYCHANGE,
                              gpsi->BitCount,
                              MAKELONG(gpsi->aiSysMet[SM_CXSCREEN], gpsi->aiSysMet[SM_CYSCREEN]),
                              SMTO_NORMAL,
                              100,
                              &ulResult );

    ERR("BitCount New %d Orig %d ChkNew %d\n", gpsi->BitCount, OrigBC, gpmdev->ppdevGlobal->gdiinfo.cBitsPixel);

    /* Not full screen and different bit count, send messages */
    if (!(flags & CDS_FULLSCREEN) &&
        gpsi->BitCount != OrigBC)
    {
        ERR("Detect settings changed.\n");
        UserSendNotifyMessage(HWND_BROADCAST, WM_SETTINGCHANGE, 0, 0);
        UserSendNotifyMessage(HWND_BROADCAST, WM_SYSCOLORCHANGE, 0, 0);
    }

    //co_IntShowDesktop(pdesk, ppdev->gdiinfo.ulHorzRes, ppdev->gdiinfo.ulVertRes);

    UserRedrawDesktop();
}

/**
 * @brief
 * Moves the desktop onto a new MDEV, whether either one spans a single display or several. The
 * live PDEV stays the one every DC holds, it takes over the new MDEV's global driver instance,
 * and the old MDEV goes away with what the desktop left behind.
 */
_Requires_exclusive_lock_held_(UserLock)
static
VOID
UserpInstallMdev(
    _In_ PMDEVOBJ pmdevOld,
    _In_ PMDEVOBJ pmdevNew)
{
    PPDEVOBJ ppdevLive = pmdevOld->ppdevGlobal;
    PPDEVOBJ ppdevNext = pmdevNew->ppdevGlobal;
    ULONG i;

    if (ppdevNext == ppdevLive)
    {
        /* The same display kept its mode, so the old desktop simply comes back */
        MDEVOBJ_vDestroy(pmdevNew);
        MDEVOBJ_vEnable(pmdevOld);
        return;
    }

    TRACE("Desktop moves from %lu to %lu display(s)\n", pmdevOld->cDev, pmdevNew->cDev);

    /* The driver instances of the old desktop go away or change hands: so
     * do the WNDOBJs they track, and the new instances set the windows up
     * again (as PDEVOBJ_bSwitchMode does for one PDEV) */
    for (i = 0; i < pmdevOld->cDev; i++)
        IntEngDeletePdevWndObjs(pmdevOld->dev[i].ppdev);
    if (pmdevOld->cDev > 1)
        IntEngDeletePdevWndObjs(ppdevLive);

    MDEVOBJ_vSwitch(pmdevOld, pmdevNew);

    /* The monitors stay with their displays */
    UserSwitchMonitorDevices((HDEV)ppdevLive, (HDEV)ppdevNext);
    EngpSetDesktopMdev(pmdevNew);

    /* The monitors move onto the new displays before the old ones can go away */
    UserUpdateMonitors();
    MDEVOBJ_vDestroy(pmdevOld);

    PDEVOBJ_vGetDeviceCaps(gpmdev->ppdevGlobal, &GdiHandleTable->DevCaps);
}

/**
 * @brief
 * Applies the settings the registry holds for every display, as Windows does
 * for ChangeDisplaySettingsEx(NULL, NULL, NULL, 0, NULL): the desktop is built
 * again from the displays attached to it, in their saved modes and places.
 * That is how a display joins or leaves the desktop.
 */
_Requires_exclusive_lock_held_(UserLock)
static
LONG
UserpApplyRegistrySettings(
    _In_ DWORD flags)
{
    PMDEVOBJ pmdevNew = NULL;
    PMONITORRECTS pmr;
    PVOID pvOldCursor;
    WORD OrigBC = gpsi->BitCount;
    POINT pt;
    LONG lResult;

    /* Where the monitors were, for the windows on them */
    pmr = UserSnapshotMonitorRects();

    /* Remove mouse pointer */
    pvOldCursor = UserSetCursor(NULL, TRUE);

    lResult = PDEVOBJ_lChangeDisplaySettings(NULL, NULL, gpmdev, &pmdevNew, FALSE);
    if (lResult == DISP_CHANGE_SUCCESSFUL)
        UserpInstallMdev(gpmdev, pmdevNew);
    else
        ERR("Failed to apply the registry settings: %ld\n", lResult);

    /* Restore mouse pointer, no hooks called */
    pvOldCursor = UserSetCursor(pvOldCursor, TRUE);
    ASSERT(pvOldCursor == NULL);

    if (lResult == DISP_CHANGE_SUCCESSFUL)
    {
        UserUpdateFullscreen(flags);

        /* Whatever user mode cached about the displays is stale now */
        EngpBumpDisplayUniqueness();

        /* Update the system metrics, with the monitors */
        InitMetrics();
        UserpUpdateDisplayMetrics();

        /* The pointer stays on the desktop when its display leaves */
        pt = gpsi->ptCursor;
        UserClipPointToMonitors(&pt.x, &pt.y);
        if (pt.x != gpsi->ptCursor.x || pt.y != gpsi->ptCursor.y)
            UserSetCursorPos(pt.x, pt.y, 0, 0, FALSE);
    }

    /* Windows on a display that left or moved go with it, or onto the primary */
    UserNormalizeWindowsToMonitors(pmr);

    UserpBroadcastDisplayChange(flags, OrigBC);
    return lResult;
}

/**
 * @brief
 * A display joins or leaves the desktop. As on Windows, a mode without a
 * size (DM_PELSWIDTH and DM_PELSHEIGHT both 0) and with DM_POSITION takes a
 * display off the desktop, and a mode for a display that is not on the desktop puts it on.
 * With CDS_UPDATEREGISTRY the registry holds it (Attach.ToDesktop, and the
 * place in Attach.RelativeX/Y), and with CDS_NORESET ChangeDisplaySettingsEx(NULL,
 * NULL, NULL, 0, NULL) applies that later. Without, the change applies now
 * and lasts until the registry settings apply again.
 *
 * @param[out] pbHandled
 * FALSE when the request is a mode change of a display on the desktop.
 */
_Requires_exclusive_lock_held_(UserLock)
static
LONG
UserpChangeDisplayAttachment(
    _In_ PUNICODE_STRING pustrDevice,
    _In_ PDEVMODEW pdm,
    _In_ DWORD flags,
    _Out_ PBOOL pbHandled)
{
    PGRAPHICS_DEVICE pGraphicsDevice;
    PPDEVOBJ ppdev;
    PDEVMODEW pdmNew = NULL;
    BOOL bDetach, bAttached, bPrimary = FALSE;
    LONG lResult = DISP_CHANGE_SUCCESSFUL;
    NTSTATUS Status;
    HKEY hkey;

    *pbHandled = FALSE;

    pGraphicsDevice = EngpFindGraphicsDevice(pustrDevice, 0);
    if (!pGraphicsDevice)
        return DISP_CHANGE_BADPARAM;

    ppdev = EngpGetPDEV(pustrDevice);
    bAttached = (ppdev != NULL);
    if (ppdev)
    {
        bPrimary = (ppdev == gpmdev->dev[0].ppdev);
        PDEVOBJ_vRelease(ppdev);
    }

    /* Without DM_POSITION, a mode without a size keeps the current size */
    bDetach = (pdm->dmFields & (DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT)) == (DM_POSITION | DM_PELSWIDTH | DM_PELSHEIGHT) &&
              pdm->dmPelsWidth == 0 && pdm->dmPelsHeight == 0;
    if (bAttached && !bDetach)
        return DISP_CHANGE_SUCCESSFUL;

    *pbHandled = TRUE;

    /* The primary display cannot leave the desktop: as on Windows, saving
     * that succeeds, and the desktop keeps it (MDEVOBJ_Create always takes
     * the primary display) */
    if (bDetach && bPrimary)
        WARN("The primary display stays on the desktop\n");

    if (!bDetach)
    {
        if ((pdm->dmFields & (DM_PELSWIDTH | DM_PELSHEIGHT)) != (DM_PELSWIDTH | DM_PELSHEIGHT))
        {
            ERR("Devmode doesn't specify the resolution.\n");
            return DISP_CHANGE_BADMODE;
        }

        if (!LDEVOBJ_bProbeAndCaptureDevmode(pGraphicsDevice, pdm, &pdmNew, FALSE))
        {
            ERR("Could not find a matching DEVMODE\n");
            return DISP_CHANGE_BADMODE;
        }
    }

    if (flags & CDS_TEST)
        goto leave;

    if (flags & CDS_UPDATEREGISTRY)
    {
        Status = UserOpenDisplaySettingsKey(&hkey, pustrDevice, flags & CDS_GLOBAL);
        if (NT_SUCCESS(Status))
        {
            if (pdmNew)
            {
                RegWriteDisplaySettings(hkey, pdmNew);
                RegWriteDisplayPosition(hkey, pdm);
            }
            else if (!bPrimary)
            {
                /* As on Windows, a display off the desktop has a mode
                 * without a size, at the place it was given */
                RegWriteDWORD(hkey, L"DefaultSettings.XResolution", 0);
                RegWriteDWORD(hkey, L"DefaultSettings.YResolution", 0);
                RegWriteDisplayPosition(hkey, pdm);
            }
            RegWriteDWORD(hkey, L"Attach.ToDesktop", !bDetach);
            ZwClose(hkey);
        }
        else
        {
            ERR("Could not open registry key\n");
            lResult = DISP_CHANGE_NOTUPDATED;
            goto leave;
        }
    }
    else if (!(flags & CDS_NORESET))
    {
        /* As on Windows, the display joins or leaves the desktop until the
         * registry settings apply again */
        if (pdmNew)
        {
            pdmNew->dmFields |= DM_POSITION;
            pdmNew->dmPosition = (pdm->dmFields & DM_POSITION) ? pdm->dmPosition : (POINTL){0, 0};
        }
        EngpSetDisplayAttachOverride(pGraphicsDevice, pdmNew);
    }

    /* The registry settings apply to this display again */
    if (flags & CDS_UPDATEREGISTRY)
        EngpClearDisplayAttachOverrides(pGraphicsDevice);

    if (!(flags & CDS_NORESET))
        lResult = UserpApplyRegistrySettings(flags);

leave:
    if (pdmNew)
        ExFreePoolWithTag(pdmNew, GDITAG_DEVMODE);
    return lResult;
}

LONG
APIENTRY
UserChangeDisplaySettings(
   PUNICODE_STRING pustrDevice,
   LPDEVMODEW pdm,
   DWORD flags,
   LPVOID lParam)
{
    DEVMODEW dm;
    LONG lResult = DISP_CHANGE_SUCCESSFUL;
    HKEY hkey;
    NTSTATUS Status;
    PPDEVOBJ ppdev;
    WORD OrigBC;
    //PDESKTOP pdesk;
    PDEVMODEW newDevMode = NULL;

    /* No mode: the registry settings of all displays, also when a display
     * is named (as on Windows, that is how a saved change of it applies) */
    if (!pdm && !(flags & (CDS_TEST | CDS_NORESET)))
    {
        if (pustrDevice && !EngpFindGraphicsDevice(pustrDevice, 0))
            return DISP_CHANGE_BADPARAM;
        /* What changed without the registry is undone */
        EngpClearDisplayAttachOverrides(NULL);
        return UserpApplyRegistrySettings(flags);
    }

    /* If no DEVMODE is given, use registry settings */
    if (!pdm)
    {
        /* Get the registry settings */
        Status = UserEnumRegistryDisplaySettings(pustrDevice, &dm);
        if (!NT_SUCCESS(Status))
        {
            ERR("Could not load registry settings\n");
            return DISP_CHANGE_BADPARAM;
        }
    }
    else if (pdm->dmSize < FIELD_OFFSET(DEVMODEW, dmFields))
    {
        return DISP_CHANGE_BADMODE; /* This is what WinXP SP3 returns */
    }
    else
    {
        dm = *pdm;
    }

    /* A display that joins or leaves the desktop */
    if (pustrDevice)
    {
        BOOL bHandled;

        lResult = UserpChangeDisplayAttachment(pustrDevice, &dm, flags, &bHandled);
        if (bHandled)
            return lResult;
        lResult = DISP_CHANGE_SUCCESSFUL;
    }

    /* Save original bit count */
    OrigBC = gpsi->BitCount;

    /* Check params */
    if ((dm.dmFields & (DM_PELSWIDTH | DM_PELSHEIGHT)) != (DM_PELSWIDTH | DM_PELSHEIGHT))
    {
        ERR("Devmode doesn't specify the resolution.\n");
        return DISP_CHANGE_BADMODE;
    }

    /* Get the PDEV */
    ppdev = EngpGetDisplayPDEV(pustrDevice);
    if (!ppdev)
    {
        ERR("Failed to get PDEV\n");
        return DISP_CHANGE_BADPARAM;
    }

    /* Fixup values */
    if (dm.dmBitsPerPel == 0 || !(dm.dmFields & DM_BITSPERPEL))
    {
        dm.dmBitsPerPel = ppdev->pdmwDev->dmBitsPerPel;
        dm.dmFields |= DM_BITSPERPEL;
    }

    if ((dm.dmFields & DM_DISPLAYFREQUENCY) && (dm.dmDisplayFrequency == 0))
        dm.dmDisplayFrequency = ppdev->pdmwDev->dmDisplayFrequency;

    /* Look for the requested DEVMODE */
    if (!LDEVOBJ_bProbeAndCaptureDevmode(ppdev->pGraphicsDevice, &dm, &newDevMode, FALSE))
    {
        ERR("Could not find a matching DEVMODE\n");
        lResult = DISP_CHANGE_BADMODE;
        goto leave;
    }
    else if (flags & CDS_TEST)
    {
        /* It's possible, go ahead! */
        lResult = DISP_CHANGE_SUCCESSFUL;
        goto leave;
    }

    /* Shall we update the registry? */
    if (flags & CDS_UPDATEREGISTRY)
    {
        /* Open the local or global settings key */
        Status = UserOpenDisplaySettingsKey(&hkey, pustrDevice, flags & CDS_GLOBAL);
        if (NT_SUCCESS(Status))
        {
            /* Store the settings */
            RegWriteDisplaySettings(hkey, newDevMode);
            RegWriteDisplayPosition(hkey, &dm);

            /* The display is on the desktop */
            RegWriteDWORD(hkey, L"Attach.ToDesktop", 1);

            /* Close the registry key */
            ZwClose(hkey);
        }
        else
        {
            ERR("Could not open registry key\n");
            lResult = DISP_CHANGE_NOTUPDATED;
        }
    }

    /* A display other than the primary one goes to the place given. As on
     * Windows, without the registry that lasts until its settings apply again */
    if (pustrDevice && ppdev != gpmdev->dev[0].ppdev)
    {
        PGRAPHICS_DEVICE pGraphicsDevice = ppdev->pGraphicsDevice;
        POINTL ptlCurrent;

        if (flags & CDS_UPDATEREGISTRY)
        {
            if (!(flags & CDS_NORESET))
                EngpClearDisplayAttachOverrides(pGraphicsDevice);
        }
        else if (!(flags & CDS_NORESET) &&
                 ((dm.dmFields & DM_POSITION) || pGraphicsDevice->bAttachOverride))
        {
            PDEVMODEW pdmPlace;

            /* The mode it is in from now on, at the place given or where the
             * override already put it */
            pdmPlace = ExAllocatePoolWithTag(PagedPool, newDevMode->dmSize + newDevMode->dmDriverExtra,
                                             GDITAG_DEVMODE);
            if (pdmPlace)
            {
                RtlCopyMemory(pdmPlace, newDevMode, newDevMode->dmSize + newDevMode->dmDriverExtra);
                pdmPlace->dmFields |= DM_POSITION;
                pdmPlace->dmPosition = (dm.dmFields & DM_POSITION) ? dm.dmPosition : pGraphicsDevice->ptlAttach;
                EngpSetDisplayAttachOverride(pGraphicsDevice, pdmPlace);
                ExFreePoolWithTag(pdmPlace, GDITAG_DEVMODE);
            }

            /* Moving it is a change, also in the same mode */
            if ((dm.dmFields & DM_POSITION) &&
                (!UserGetMonitorOrigin((HDEV)ppdev, &ptlCurrent) ||
                 ptlCurrent.x != dm.dmPosition.x || ptlCurrent.y != dm.dmPosition.y))
            {
                flags |= CDS_RESET;
            }
        }
    }

    /* Check if DEVMODE matches the current mode */
    if (newDevMode->dmSize == ppdev->pdmwDev->dmSize &&
        RtlCompareMemory(newDevMode, ppdev->pdmwDev, newDevMode->dmSize) == newDevMode->dmSize &&
        !(flags & CDS_RESET))
    {
        ERR("DEVMODE matches, nothing to do\n");

        /* As on Windows, the call is still the most recent change: with
         * CDS_FULLSCREEN, the registry settings apply again when its process exits */
        if (!(flags & CDS_NORESET))
            UserUpdateFullscreen(flags);
        goto leave;
    }

    /* Shall we apply the settings? */
    if (!(flags & CDS_NORESET))
    {
        ULONG_PTR ulResult;
        PVOID pvOldCursor;
        PMONITORRECTS pmr;

        /* Where the monitors were, for the windows on them */
        pmr = UserSnapshotMonitorRects();

        /* Remove mouse pointer */
        pvOldCursor = UserSetCursor(NULL, TRUE);

        /* Do the mode switch */
        ulResult = PDEVOBJ_bSwitchMode(ppdev, newDevMode);

        /* Restore mouse pointer, no hooks called */
        pvOldCursor = UserSetCursor(pvOldCursor, TRUE);
        ASSERT(pvOldCursor == NULL);

        /* Check for success or failure */
        if (!ulResult)
        {
            /* Setting mode failed */
            ERR("Failed to set mode\n");

            /* Set the correct return value */
            if ((flags & CDS_UPDATEREGISTRY) && (lResult != DISP_CHANGE_NOTUPDATED))
                lResult = DISP_CHANGE_RESTART;
            else
                lResult = DISP_CHANGE_FAILED;
        }
        else
        {
            /* Setting mode succeeded */
            lResult = DISP_CHANGE_SUCCESSFUL;
            ExFreePoolWithTag(ppdev->pdmwDev, GDITAG_DEVMODE);
            ppdev->pdmwDev = newDevMode;

            UserUpdateFullscreen(flags);

            /* Whatever user mode cached about the displays is stale now */
            EngpBumpDisplayUniqueness();

            /* Update the system metrics */
            InitMetrics();

            if (gpmdev->cDev > 1)
            {
                ULONG i;

                /* The displays move to fit the new size, and the desktop
                 * gets a surface of its new size */
                MDEVOBJ_vLayout(gpmdev);
                if (!PDEVOBJ_bSwitchMode(gpmdev->ppdevGlobal, (PDEVMODEW)gpmdev))
                    ERR("Failed to resize the desktop surface\n");
                for (i = 0; i < gpmdev->cDev; i++)
                    UserUpdateMonitorSize((HDEV)gpmdev->dev[i].ppdev);

                /* Update the system metrics again, for the monitors */
                InitMetrics();
            }
            else
            {
                /* Set new size of the monitor */
                UserUpdateMonitorSize((HDEV)ppdev);
            }

            UserpUpdateDisplayMetrics();
        }

        /* Windows on a display that changed size or moved stay on it */
        UserNormalizeWindowsToMonitors(pmr);

        /*
         * Refresh the display on success and even on failure,
         * since the display may have been messed up.
         */
        UserpBroadcastDisplayChange(flags, OrigBC);
    }

leave:
    if (newDevMode && newDevMode != ppdev->pdmwDev)
        ExFreePoolWithTag(newDevMode, GDITAG_DEVMODE);

    /* Release the PDEV */
    PDEVOBJ_vRelease(ppdev);

    return lResult;
}

VOID
UserDisplayNotifyShutdown(
    PPROCESSINFO ppiCurrent)
{
    if (ppiCurrent == gpFullscreen)
    {
        UserChangeDisplaySettings(NULL, NULL, 0, NULL);
        if (gpFullscreen)
            ERR("Failed to restore display mode!\n");
    }
}

LONG
APIENTRY
NtUserChangeDisplaySettings(
    PUNICODE_STRING pustrDevice,
    LPDEVMODEW lpDevMode,
    DWORD dwflags,
    LPVOID lParam)
{
    WCHAR awcDevice[CCHDEVICENAME];
    UNICODE_STRING ustrDevice;
    DEVMODEW dmLocal;
    WORD dmSize;
    LONG lRet;

    /* Check arguments */
    if ((dwflags != CDS_VIDEOPARAMETERS) && (lParam != NULL))
    {
        EngSetLastError(ERROR_INVALID_PARAMETER);
        return DISP_CHANGE_BADPARAM;
    }

    /* Check flags */
    if ((dwflags & (CDS_GLOBAL|CDS_NORESET)) && !(dwflags & CDS_UPDATEREGISTRY))
    {
        return DISP_CHANGE_BADFLAGS;
    }

    if ((dwflags & CDS_RESET) && (dwflags & CDS_NORESET))
    {
        return DISP_CHANGE_BADFLAGS;
    }

    /* Copy the device name */
    if (pustrDevice)
    {
        /* Initialize destination string */
        RtlInitEmptyUnicodeString(&ustrDevice, awcDevice, sizeof(awcDevice));

        _SEH2_TRY
        {
            /* Read the UNICODE_STRING only once, the program can change it */
            UNICODE_STRING ustrUnsafe = ProbeForReadUnicodeString(pustrDevice);
            ProbeForRead(ustrUnsafe.Buffer, ustrUnsafe.Length, 1);

            /* Copy the string */
            RtlCopyUnicodeString(&ustrDevice, &ustrUnsafe);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Set and return error */
            SetLastNtError(_SEH2_GetExceptionCode());
            _SEH2_YIELD(return DISP_CHANGE_BADPARAM);
        }
        _SEH2_END

        pustrDevice = &ustrDevice;
   }

    /* Copy devmode */
    if (lpDevMode)
    {
        _SEH2_TRY
        {
            /* Probe the size field of the structure */
            ProbeForRead(lpDevMode, RTL_SIZEOF_THROUGH_FIELD(DEVMODEW, dmSize), 1);

            /* Calculate usable size */
            dmSize = min(sizeof(dmLocal), *(volatile WORD *)&lpDevMode->dmSize);

            /* Probe and copy the full DEVMODE. What a smaller one does not have is zero. */
            RtlZeroMemory(&dmLocal, sizeof(dmLocal));
            ProbeForRead(lpDevMode, dmSize, 1);
            RtlCopyMemory(&dmLocal, lpDevMode, dmSize);
            dmLocal.dmSize = dmSize;
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            /* Set and return error */
            SetLastNtError(_SEH2_GetExceptionCode());
            _SEH2_YIELD(return DISP_CHANGE_BADPARAM);
        }
        _SEH2_END

        /* Windows needs all members up to this one */
        if (dmSize < FIELD_OFFSET(DEVMODEW, dmICMMethod))
            return DISP_CHANGE_BADMODE;

        /* Check for extra parameters */
        if (dmLocal.dmDriverExtra > 0)
        {
            /* FIXME: TODO */
            ERR("lpDevMode->dmDriverExtra is IGNORED!\n");
            dmLocal.dmDriverExtra = 0;
        }

        /* Use the local structure */
        lpDevMode = &dmLocal;
    }

    // FIXME: Copy videoparameters

    /* Acquire global USER lock */
    UserEnterExclusive();

    /* Call internal function */
    lRet = UserChangeDisplaySettings(pustrDevice, lpDevMode, dwflags, NULL);

    /* Release lock */
    UserLeave();

    return lRet;
}
