/*
 * PROJECT:     ReactOS API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test that the compiler keeps NULL checks after a strdup call
 * COPYRIGHT:   Copyright 2026 ReactOS Team
 */

#include <apitest.h>
#include <string.h>
#include <stdlib.h>

#ifdef _MSC_VER
#define strdup _strdup
#endif

/* volatile, so that the compiler can't know what is in it */
static const char * volatile String;
static char *Copy;

/* GCC needs more than -O1 for it, unless it gets inlined */
#if defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("Os")))
#endif
static int CopyAndCheck(const char *Source)
{
    /* strdup(NULL) is allowed on Windows: it returns NULL */
    Copy = strdup(Source);

    if (Source && Source[0] != '\0')
        return 1;
    return 0;
}

START_TEST(strdup)
{
    String = NULL;
    ok(CopyAndCheck(String) == 0, "NULL is not a string\n");
    ok(Copy == NULL, "Got %p\n", Copy);

    String = "";
    ok(CopyAndCheck(String) == 0, "The string is empty\n");
    ok(Copy != NULL && !strcmp(Copy, ""), "Got '%s'\n", Copy);
    free(Copy);

    String = "a";
    ok(CopyAndCheck(String) == 1, "The string is not empty\n");
    ok(Copy != NULL && !strcmp(Copy, "a"), "Got '%s'\n", Copy);
    free(Copy);
}
