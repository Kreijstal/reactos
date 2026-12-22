#pragma once

/* Monitor object */
typedef struct _MONITOR
{
    HEAD head;
    struct _MONITOR* pMonitorNext;
    union
    {
        DWORD   dwMONFlags;
        struct
        {
            DWORD   IsVisible: 1;
            DWORD   IsPalette: 1;
            DWORD   IsPrimary: 1; /* Whether this is the primary monitor */
        };
    };
    RECT    rcMonitor;
    RECT    rcWork;
    HRGN    hrgnMonitor;
    SHORT   cFullScreen;
    SHORT   cWndStack;
    HDEV    hDev;
} MONITOR, *PMONITOR;

/* Where the monitors were before a display change */
typedef struct _MONITORRECTS
{
    ULONG cMonitors;
    struct
    {
        HMONITOR hMonitor;
        RECT rcMonitor;
    } amr[ANYSIZE_ARRAY];
} MONITORRECTS, *PMONITORRECTS;

NTSTATUS NTAPI UserAttachMonitor(IN HDEV hDev);
NTSTATUS NTAPI UserDetachMonitor(HDEV hDev);
NTSTATUS NTAPI UserUpdateMonitorSize(IN HDEV hDev);
VOID NTAPI UserSwitchMonitorDevices(IN HDEV hDev1, IN HDEV hDev2);
VOID NTAPI UserUpdateMonitors(VOID);
BOOL NTAPI UserGetMonitorOrigin(IN HDEV hDev, OUT PPOINTL pptlOrigin);
PMONITOR NTAPI UserGetMonitorObject(IN HMONITOR);
PMONITOR NTAPI UserGetPrimaryMonitor(VOID);
PMONITOR NTAPI UserMonitorFromRect(PRECTL,DWORD);
PMONITOR FASTCALL UserMonitorFromPoint(POINT,DWORD);
ULONG NTAPI UserGetVirtualScreen(OUT PRECTL prcl, OUT PBOOL pbSameFormat);
VOID NTAPI UserClipPointToMonitors(IN OUT PLONG px, IN OUT PLONG py);
PMONITORRECTS NTAPI UserSnapshotMonitorRects(VOID);
VOID NTAPI UserNormalizeWindowsToMonitors(_In_opt_ _Post_invalid_ PMONITORRECTS pmr);
HMONITOR FASTCALL IntGetMonitorFromRect(_In_ LPCRECTL pRect, _In_ DWORD dwFlags);

/* EOF */
