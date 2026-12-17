/* SPDX-License-Identifier: GPL-2.0-or-later
 * The OpenGL ICD nouveau.sys names for framebuf (displays/framebuf/opengl.h):
 * the OpenGLDriver value of the device key, which nouveau.inf and
 * nouveau_reg.inf set to RosMesa, returned through IOCTL_FB_QUERY_OPENGL.
 * Plain functions, so that test_opengl.c runs them on the host.
 */
#pragma once

/* A REG_SZ OpenGLDriver value into Name. A missing, empty, unterminated,
 * embedded-NUL or too long value names no ICD: FALSE, Name left empty. */
static inline BOOLEAN
NvOpenGlName(WCHAR Name[FB_OPENGL_NAME_CHARS], const void *Data, ULONG Length)
{
    const WCHAR *Value = Data;
    ULONG Chars = Length / sizeof(WCHAR), i;

    Name[0] = 0;
    if (!Data || Length % sizeof(WCHAR) || Chars < 2 || Value[Chars - 1] ||
        Chars > FB_OPENGL_NAME_CHARS)
        return FALSE;
    for (i = 0; i < Chars - 1; ++i)
        if (!Value[i])
            return FALSE;
    for (i = 0; i < Chars; ++i)
        Name[i] = Value[i];
    return TRUE;
}

/* The IOCTL_FB_QUERY_OPENGL answer: the bytes returned, 0 if no ICD is
 * named (framebuf then reports none) or the buffer is too small (*Small). */
static inline ULONG
NvOpenGlQuery(const WCHAR Name[FB_OPENGL_NAME_CHARS], void *Out, ULONG OutLength,
              BOOLEAN *Small)
{
    FB_OPENGL_DRIVER *Driver = Out;
    ULONG i;

    *Small = FALSE;
    if (!Name[0])
        return 0;
    if (!Out || OutLength < sizeof(*Driver))
    {
        *Small = TRUE;
        return 0;
    }
    for (i = 0; i < FB_OPENGL_NAME_CHARS; ++i)
        Driver->Name[i] = Name[i];
    return sizeof(*Driver);
}
