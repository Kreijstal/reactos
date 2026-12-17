/* SPDX-License-Identifier: GPL-2.0-or-later
 * Host test of the ICD nouveau.sys names (nouveau_opengl.h): the
 * OpenGLDriver registry value, the IOCTL_FB_QUERY_OPENGL answer, and what
 * framebuf then tells opengl32 (displays/framebuf/opengl.h).
 *
 * cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_opengl.c -o /tmp/nvgl && /tmp/nvgl
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t ULONG;
typedef uint16_t WCHAR;
typedef unsigned char BOOLEAN;
typedef void *PVOID;
#define TRUE 1
#define FALSE 0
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
#include "nouveau_opengl.h"

/* opengl32's icdload.c */
typedef struct
{
    ULONG Version;
    ULONG DriverVersion;
    WCHAR DriverName[MAX_PATH + 1];
} Drv_Opengl_Info;

static const WCHAR RosMesa[] = {'R', 'o', 's', 'M', 'e', 's', 'a', 0};

/* What the registry hands the callback for a REG_SZ of Chars WCHARs. */
static BOOLEAN
Read(WCHAR Name[FB_OPENGL_NAME_CHARS], const WCHAR *Value, ULONG Chars)
{
    memset(Name, 0x55, FB_OPENGL_NAME_CHARS * sizeof(WCHAR));
    return NvOpenGlName(Name, Value, Chars * sizeof(WCHAR));
}

int
main(void)
{
    WCHAR Name[FB_OPENGL_NAME_CHARS], Value[FB_OPENGL_NAME_CHARS + 2], Pdev[FB_OPENGL_NAME_CHARS];
    FB_OPENGL_DRIVER Reply;
    Drv_Opengl_Info Info;
    ULONG Query, i;
    BOOLEAN Small;

    /* The value: RosMesa as the INFs write it. */
    assert(Read(Name, RosMesa, 8) && !memcmp(Name, RosMesa, sizeof(RosMesa)));
    /* Missing, empty, odd-sized, unterminated, embedded NUL: no ICD. */
    assert(!NvOpenGlName(Name, NULL, 0) && !Name[0]);
    assert(!Read(Name, RosMesa + 7, 1) && !Name[0]);
    assert(!NvOpenGlName(Name, RosMesa, 15) && !Name[0]);
    assert(!Read(Name, RosMesa, 7) && !Name[0]);
    memcpy(Value, RosMesa, sizeof(RosMesa));
    Value[3] = 0;
    assert(!Read(Name, Value, 8) && !Name[0]);
    /* The longest name that fits with its NUL, and one longer. */
    for (i = 0; i < FB_OPENGL_NAME_CHARS + 2; ++i)
        Value[i] = 'A';
    Value[FB_OPENGL_NAME_CHARS - 1] = 0;
    assert(Read(Name, Value, FB_OPENGL_NAME_CHARS) && Name[FB_OPENGL_NAME_CHARS - 2] == 'A' &&
           !Name[FB_OPENGL_NAME_CHARS - 1]);
    Value[FB_OPENGL_NAME_CHARS - 1] = 'A';
    Value[FB_OPENGL_NAME_CHARS] = 0;
    assert(!Read(Name, Value, FB_OPENGL_NAME_CHARS + 1) && !Name[0]);

    /* The IOCTL: nothing named, nothing returned and no error. */
    memset(&Reply, 0xcc, sizeof(Reply));
    assert(NvOpenGlQuery(Name, &Reply, sizeof(Reply), &Small) == 0 && !Small);
    /* Named: the whole buffer, NUL-padded as read. */
    memset(Name, 0, sizeof(Name));
    assert(Read(Name, RosMesa, 8));
    for (i = 8; i < FB_OPENGL_NAME_CHARS; ++i)
        Name[i] = 0;
    assert(NvOpenGlQuery(Name, &Reply, sizeof(Reply), &Small) == sizeof(Reply) && !Small);
    assert(!memcmp(Reply.Name, RosMesa, sizeof(RosMesa)));
    assert(NvOpenGlQuery(Name, &Reply, sizeof(Reply) - 1, &Small) == 0 && Small);
    assert(NvOpenGlQuery(Name, NULL, sizeof(Reply), &Small) == 0 && Small);

    /* framebuf keeps the reply per PDEV and answers opengl32 with it. */
    assert(NvOpenGlQuery(Name, &Reply, sizeof(Reply), &Small) == sizeof(Reply));
    memcpy(Pdev, Reply.Name, sizeof(Pdev));
    Pdev[FB_OPENGL_NAME_CHARS - 1] = 0;
    Query = OPENGL_GETINFO;
    assert(FbOpenGlEscape(Pdev, QUERYESCSUPPORT, sizeof(Query), &Query, 0, NULL) == 1);
    Query = OPENGL_GETINFO_DRVNAME;
    memset(&Info, 0xcc, sizeof(Info));
    assert(FbOpenGlEscape(Pdev, OPENGL_GETINFO, sizeof(Query), &Query, sizeof(Info), &Info) ==
           sizeof(Info));
    assert(!memcmp(Info.DriverName, RosMesa, sizeof(RosMesa)));

    printf("nouveau opengl: PASS\n");
    return 0;
}
