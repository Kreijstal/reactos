#define STANDALONE
#include <apitest.h>

extern void func_lxrun(void);

const struct test winetest_testlist[] =
{
    { "lxrun", func_lxrun },
    { 0, 0 }
};
