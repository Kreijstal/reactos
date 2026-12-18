/*
 * PROJECT:     ReactOS samlib.dll API Tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test list
 */

#define STANDALONE
#include <apitest.h>

extern void func_SamRemoveMemberFromForeignDomain(void);

const struct test winetest_testlist[] =
{
    { "SamRemoveMemberFromForeignDomain", func_SamRemoveMemberFromForeignDomain },

    { 0, 0 }
};
