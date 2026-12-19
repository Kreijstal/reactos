#define STANDALONE
#include <apitest.h>

extern void func_warp(void);

const struct test winetest_testlist[] =
{
    { "warp", func_warp },
    { 0, 0 }
};
