#define STANDALONE
#include <apitest.h>

extern void func_families(void);

const struct test winetest_testlist[] =
{
    { "families", func_families },
    { 0, 0 }
};
