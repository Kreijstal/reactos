/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of framebuf's OpenGL ICD answer (displays/framebuf/opengl.h):
 * the two escapes opengl32's IntGetIcdData sends, in its order, with
 * its Drv_Opengl_Info.
 *
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_opengl.c -o "$TMPDIR/opengl"
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint16_t WCHAR;
typedef void *PVOID;
#define MAX_PATH 260
#define QUERYESCSUPPORT 8
#define OPENGL_GETINFO 4353
#define OPENGL_GETINFO_DRVNAME 0
#define CTL_CODE(T, F, M, A) ((T) << 16 | (A) << 14 | (F) << 2 | (M))
#define FILE_DEVICE_VIDEO 0x23
#define METHOD_BUFFERED 0
#define FILE_ANY_ACCESS 0
#define RtlCopyMemory memcpy
#define RtlZeroMemory(D, N) memset((D), 0, (N))
#include "../../displays/framebuf/opengl.h"

/* opengl32's icdload.c */
typedef struct
{
    ULONG Version;
    ULONG DriverVersion;
    WCHAR DriverName[MAX_PATH + 1];
} Drv_Opengl_Info;

static const WCHAR RosMesa[] = {'R', 'o', 's', 'M', 'e', 's', 'a', 0};

int
main(void)
{
    WCHAR Name[FB_OPENGL_NAME_CHARS] = {0}, Long[FB_OPENGL_NAME_CHARS];
    ULONG Query = OPENGL_GETINFO, Other = 4354, i;
    Drv_Opengl_Info Info;

    /* No name from the miniport: no OpenGL, opengl32 draws in software. */
    assert(FbOpenGlEscape(Name, QUERYESCSUPPORT, sizeof(Query), &Query, 0, NULL) == 0);
    Query = OPENGL_GETINFO_DRVNAME;
    assert(FbOpenGlEscape(Name, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), &Info) == 0);

    memcpy(Name, RosMesa, sizeof(RosMesa));
    Query = OPENGL_GETINFO;
    assert(FbOpenGlEscape(Name, QUERYESCSUPPORT, sizeof(Query), &Query, 0, NULL) == 1);
    assert(FbOpenGlEscape(Name, QUERYESCSUPPORT, sizeof(Other), &Other, 0, NULL) == 0);
    assert(FbOpenGlEscape(Name, QUERYESCSUPPORT, 2, &Query, 0, NULL) == 0);
    assert(FbOpenGlEscape(Name, QUERYESCSUPPORT, sizeof(Query), NULL, 0, NULL) == 0);

    Query = OPENGL_GETINFO_DRVNAME;
    memset(&Info, 0xcc, sizeof(Info));
    assert(FbOpenGlEscape(Name, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), &Info) == sizeof(Info));
    assert(Info.Version == 1 && Info.DriverVersion == 1);
    assert(!memcmp(Info.DriverName, RosMesa, sizeof(RosMesa)));
    for (i = sizeof(RosMesa) / sizeof(WCHAR); i <= MAX_PATH; ++i)
        assert(Info.DriverName[i] == 0);
    assert(FbOpenGlEscape(Name, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info) - 1, &Info) == 0);
    assert(FbOpenGlEscape(Name, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), NULL) == 0);
    Query = 1;
    assert(FbOpenGlEscape(Name, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), &Info) == 0);

    /* A name filling the buffer without a terminator stays inside it. */
    for (i = 0; i < FB_OPENGL_NAME_CHARS; ++i)
        Long[i] = 'A';
    Query = OPENGL_GETINFO_DRVNAME;
    assert(FbOpenGlEscape(Long, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), &Info) == sizeof(Info));
    assert(Info.DriverName[FB_OPENGL_NAME_CHARS - 1] == 'A' && Info.DriverName[FB_OPENGL_NAME_CHARS] == 0);

    printf("opengl: PASS\n");
    return 0;
}
