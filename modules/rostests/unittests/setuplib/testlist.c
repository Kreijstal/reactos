#define STANDALONE
#include <apitest.h>

extern void func_IsValidInstallDirectory(void);
extern void func_UnattendXml(void);

const struct test winetest_testlist[] =
{
    { "IsValidInstallDirectory", func_IsValidInstallDirectory },
    { "UnattendXml", func_UnattendXml },
    { 0, 0 }
};
