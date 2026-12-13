/*
 * PROJECT:     ReactOS display drivers
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Optional Mesa ICD discovery for software-rendered displays.
 */

#pragma once

/* IntGetIcdData in opengl32 first checks for a native WDDM ICD, then
 * queries the display driver with this escape. Keep Drv_Opengl_Info's
 * layout and version numbers in sync with the RosMesa registration. */
static ULONG APIENTRY
RosMesaEscape(SURFOBJ *Surface, ULONG Escape, ULONG InputSize, PVOID Input,
              ULONG OutputSize, PVOID Output)
{
    static const struct
    {
        ULONG Version;
        ULONG DriverVersion;
        WCHAR DriverName[MAX_PATH + 1];
    } Info = {1, 1, L"RosMesa"};
    ULONG Query;

    UNREFERENCED_PARAMETER(Surface);
    if (!Input || InputSize < sizeof(Query))
        return 0;
    RtlCopyMemory(&Query, Input, sizeof(Query));
    if (Escape == QUERYESCSUPPORT)
        return Query == OPENGL_GETINFO;
    /* OPENGL_GETINFO_DRVNAME is query zero. */
    if (Escape != OPENGL_GETINFO || Query != 0 ||
        !Output || OutputSize < sizeof(Info))
        return 0;
    RtlCopyMemory(Output, &Info, sizeof(Info));
    return sizeof(Info);
}
