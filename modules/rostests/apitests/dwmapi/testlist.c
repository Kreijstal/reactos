#define STANDALONE
#include <apitest.h>

extern void func_glass(void);

const struct test winetest_testlist[] =
{
    { "glass", func_glass },
    { 0, 0 }
};
