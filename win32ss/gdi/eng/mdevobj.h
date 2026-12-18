#ifndef __WIN32K_MDEVOBJ_H
#define __WIN32K_MDEVOBJ_H

/* Type definitions ***********************************************************/

typedef struct _PDEVOBJ *PPDEVOBJ;

typedef struct _MDEVDISPLAY
{
    PPDEVOBJ ppdev;
    RECTL rcl; /* Position of the display on the desktop surface */
} MDEVDISPLAY, *PMDEVDISPLAY;

typedef struct _MDEVOBJ
{
    ULONG cDev;
    PPDEVOBJ ppdevGlobal;
    POINTL ptlOrigin; /* Where (0,0) of the desktop surface is on the screen */
    MDEVDISPLAY dev[0];
} MDEVOBJ, *PMDEVOBJ;

/* Globals ********************************************************************/

extern PMDEVOBJ gpmdev; /* FIXME: should be stored in gpDispInfo->pmdev */

/* Function prototypes ********************************************************/

VOID
MDEVOBJ_vEnable(
    _Inout_ PMDEVOBJ pmdev);

BOOL
MDEVOBJ_bDisable(
    _Inout_ PMDEVOBJ pmdev);

/* Place the displays of an MDEV on the desktop. dev[0] is the primary display
 * and sits at (0,0) of the screen; every other display keeps the position
 * stored in its registry settings, which may be left of or above it, or goes
 * to the right of the displays placed before it. The desktop surface starts
 * at the top left display: ptlOrigin is that place on the screen, and every
 * dev[].rcl is relative to it. */
VOID
MDEVOBJ_vLayout(
    _Inout_ PMDEVOBJ pmdev);

/* Size of the desktop covered by the displays of an MDEV */
VOID
MDEVOBJ_vGetDesktopSize(
    _In_ PMDEVOBJ pmdev,
    _Out_ PSIZEL psizl);

/* Position of a display of an MDEV on the desktop surface; add ptlOrigin for
 * its place on the screen */
BOOL
MDEVOBJ_bGetDisplayRect(
    _In_ PMDEVOBJ pmdev,
    _In_ PPDEVOBJ ppdev,
    _Out_ PRECTL prcl);

/* The display that GDI sends the OpenGL escapes and WNDOBJ_SETUP of a window
 * to, as Windows does: the display whose WNDOBJ tracks the window already
 * (ppdevTracking), else the only display that the window rectangle
 * prclWindow (desktop coordinates) is on. NULL if it is on several. The
 * meta PDEV holds the display PDEV; the caller holds the meta PDEV. */
PPDEVOBJ
MultiFindDisplay(
    _In_ PPDEVOBJ ppdevMeta,
    _In_ const RECTL *prclWindow,
    _In_opt_ PPDEVOBJ ppdevTracking);

/* A display drew prcl (desktop coordinates) on its own, without GDI, as an
 * OpenGL driver draws in its windows: the desktop surface of the meta PDEV
 * reads it back before GDI next draws there or reads from there. Under the
 * lock of the meta PDEV. */
VOID
MultiStaleAdd(
    _In_ PPDEVOBJ ppdevMeta,
    _In_ PPDEVOBJ ppdevDisplay,
    _In_ const RECTL *prcl);

/* GDI drew prcl (display coordinates) through a DC of a display of a desktop
 * of several displays, not through the desktop: the desktop surface reads it
 * back before GDI next draws there or reads from there. Without any lock. */
VOID
MultiDisplayDrawn(
    _In_ PPDEVOBJ ppdevDisplay,
    _In_ const RECTL *prcl);

/* Create a new MDEV:
 * - pustrDeviceName: name of the device to put in MDEV. If NULL, will put all graphics devices in MDEV
 * - pdm: settings associated to pustrDeviceName. Unused if pustrDeviceName is NULL.
 * Return value: the new MDEV (or NULL in case of error)
 */
PMDEVOBJ
MDEVOBJ_Create(
    _In_opt_ PUNICODE_STRING pustrDeviceName,
    _In_opt_ PDEVMODEW pdm);

VOID
MDEVOBJ_vDestroy(
    _Inout_ PMDEVOBJ pmdev);

/* Moves the desktop from one MDEV to another; see mdevobj.c */
VOID
MDEVOBJ_vSwitch(
    _Inout_ PMDEVOBJ pmdevOld,
    _Inout_ PMDEVOBJ pmdevNew);

#endif /* !__WIN32K_MDEVOBJ_H */
