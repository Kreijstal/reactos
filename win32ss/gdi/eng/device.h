
#pragma once

#define TAG_GDEV 'gdev'

VOID
NTAPI
PDEVOBJ_vRefreshModeList(
    PPDEVOBJ ppdev);

VOID
APIENTRY
EngFileWrite(
    _In_ PFILE_OBJECT pFileObject,
    _In_reads_(nLength) PVOID lpBuffer,
    _In_ SIZE_T nLength,
    _Out_ PSIZE_T lpBytesWritten);

NTSTATUS
NTAPI
EngpUpdateMonitorDevices(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice);

PGRAPHICS_DEVICE
NTAPI
EngpFindGraphicsDevice(
    _In_opt_ PUNICODE_STRING pustrDevice,
    _In_ ULONG iDevNum);

PGRAPHICS_DEVICE
NTAPI
EngpRegisterGraphicsDevice(
    _In_ PUNICODE_STRING pustrDeviceName,
    _In_ PUNICODE_STRING pustrDiplayDrivers,
    _In_ PUNICODE_STRING pustrDescription);

NTSTATUS
EngpUpdateGraphicsDeviceList(VOID);

/* Read configuration of a graphics card from registry:
 * - pGraphicsDevice: instance of the graphics card
 * - pdm: on output, contains the values read in registry
 * Return value: a STATUS_* value
 * Assume that pdm has already been zero-filled.
 * Note that dmFields is not updated. */
NTSTATUS
EngpGetDisplayDriverParameters(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice,
    _Out_ PDEVMODEW pdm);

/* Read how a display joins the desktop: from what ChangeDisplaySettingsEx
 * set without the registry, else from its registry settings:
 * - pbAttach: Attach.ToDesktop; TRUE when the value is absent
 * - pptlPosition: Attach.RelativeX/Y; *pbPosition is FALSE when absent */
VOID
EngpGetDisplayAttachSettings(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice,
    _Out_ PBOOL pbAttach,
    _Out_ PPOINTL pptlPosition,
    _Out_ PBOOL pbPosition);

/* The settings key of an adapter (named in HARDWARE\DEVICEMAP\VIDEO), NULL if none */
HKEY
EngpGetRegistryHandleFromDeviceMap(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice);

/* A display joins (pdm, the mode it is captured from) or leaves (NULL) the
 * desktop until its registry settings apply again */
VOID
EngpSetDisplayAttachOverride(
    _Inout_ PGRAPHICS_DEVICE pGraphicsDevice,
    _In_opt_ PDEVMODEW pdm);

/* The registry settings of the display (NULL: of every display) apply again */
VOID
EngpClearDisplayAttachOverrides(
    _In_opt_ PGRAPHICS_DEVICE pGraphicsDevice);

/* Tells user mode that what it cached about the displays is stale */
VOID
NTAPI
EngpBumpDisplayUniqueness(VOID);

/* The graphics device that holds the primary display, or NULL */
PGRAPHICS_DEVICE
EngpGetPrimaryGraphicsDevice(VOID);

/* Read acceleration level of a graphics card from registry
 * - pGraphicsDevice: instance of the graphics card
 * - Return value: acceleration level stored in registry */
DWORD
EngpGetDisplayDriverAccelerationLevel(
    _In_ PGRAPHICS_DEVICE pGraphicsDevice);

CODE_SEG("INIT")
NTSTATUS
NTAPI
InitDeviceImpl(VOID);

