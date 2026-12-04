#define STANDALONE
#include <apitest.h>

extern void func_DelayLoadActCtx(void);
extern void func_LoadWithoutGui(void);

const struct test winetest_testlist[] =
{
    { "DelayLoadActCtx", func_DelayLoadActCtx },
    { "LoadWithoutGui", func_LoadWithoutGui },
    { 0, 0 }
};
