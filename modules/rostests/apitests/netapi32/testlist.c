/*
 * PROJECT:     ReactOS netapi32.dll API Tests
 * LICENSE:     GPL-2.0+ (https://spdx.org/licenses/GPL-2.0+)
 * PURPOSE:     Test list
 * COPYRIGHT:   Copyright 2017 Colin Finck (colin@reactos.org)
 */

#define STANDALONE
#include <apitest.h>

extern void func_DsRoleGetPrimaryDomainInformation(void);
extern void func_NetScheduleJobEnum(void);
extern void func_NetShare(void);
extern void func_NetUserAdd(void);
extern void func_NetUserDel(void);
extern void func_SharedSvcHost(void);

const struct test winetest_testlist[] =
{
    { "DsRoleGetPrimaryDomainInformation", func_DsRoleGetPrimaryDomainInformation },
    { "NetScheduleJobEnum", func_NetScheduleJobEnum },
    { "NetShare", func_NetShare },
    { "NetUserAdd", func_NetUserAdd },
    { "NetUserDel", func_NetUserDel },
    { "SharedSvcHost", func_SharedSvcHost },

    { 0, 0 }
};
