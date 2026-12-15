#ifndef __WIN32K_MDEVOBJ_H
#define __WIN32K_MDEVOBJ_H

/* Type definitions ***********************************************************/

typedef struct _PDEVOBJ *PPDEVOBJ;

typedef struct _MDEVDISPLAY
{
    PPDEVOBJ ppdev;
    RECTL rcl; /* Position of the display on the desktop */
} MDEVDISPLAY, *PMDEVDISPLAY;

typedef struct _MDEVOBJ
{
    ULONG cDev;
    PPDEVOBJ ppdevGlobal;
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
 * and sits at (0,0); every other display keeps the position stored in its
 * registry settings, or goes to the right of the displays placed before it. */
VOID
MDEVOBJ_vLayout(
    _Inout_ PMDEVOBJ pmdev);

/* Size of the desktop covered by the displays of an MDEV */
VOID
MDEVOBJ_vGetDesktopSize(
    _In_ PMDEVOBJ pmdev,
    _Out_ PSIZEL psizl);

/* Position of a display of an MDEV on the desktop */
BOOL
MDEVOBJ_bGetDisplayRect(
    _In_ PMDEVOBJ pmdev,
    _In_ PPDEVOBJ ppdev,
    _Out_ PRECTL prcl);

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

#endif /* !__WIN32K_MDEVOBJ_H */
