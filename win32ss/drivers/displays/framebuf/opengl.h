/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

/* The OpenGL ICD of an adapter. The miniport reads the name from the
 * REG_SZ value OpenGLDriver of its device key (where its INF puts it)
 * and returns it NUL-terminated; framebuf answers OPENGL_GETINFO with it.
 * opengl32 then loads the DLL that OpenGLDrivers\<name> names, and draws
 * in software if that key does not exist. */
#define IOCTL_FB_QUERY_OPENGL CTL_CODE(FILE_DEVICE_VIDEO, 0x988, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define FB_OPENGL_NAME_CHARS 64
typedef struct
{
    WCHAR Name[FB_OPENGL_NAME_CHARS];
} FB_OPENGL_DRIVER;

#ifdef OPENGL_GETINFO /* display drivers */
/* QUERYESCSUPPORT and OPENGL_GETINFO for the ICD Name, as IntGetIcdData
 * in opengl32 asks them. Drv_Opengl_Info's layout. */
static ULONG
FbOpenGlEscape(const WCHAR *Name, ULONG Escape, ULONG InputSize, PVOID Input,
               ULONG OutputSize, PVOID Output)
{
    struct
    {
        ULONG Version;
        ULONG DriverVersion;
        WCHAR DriverName[MAX_PATH + 1];
    } Info;
    ULONG Query, i;

    if (!Name[0] || !Input || InputSize < sizeof(Query))
        return 0;
    RtlCopyMemory(&Query, Input, sizeof(Query));
    if (Escape == QUERYESCSUPPORT)
        return Query == OPENGL_GETINFO;
    /* OPENGL_GETINFO_DRVNAME is query zero. */
    if (Escape != OPENGL_GETINFO || Query != 0 || !Output || OutputSize < sizeof(Info))
        return 0;
    RtlZeroMemory(&Info, sizeof(Info));
    Info.Version = 1;
    Info.DriverVersion = 1;
    for (i = 0; i < FB_OPENGL_NAME_CHARS && Name[i]; ++i)
        Info.DriverName[i] = Name[i];
    RtlCopyMemory(Output, &Info, sizeof(Info));
    return sizeof(Info);
}
#endif
