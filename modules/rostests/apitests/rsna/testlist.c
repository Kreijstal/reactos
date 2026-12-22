#define STANDALONE
#include <apitest.h>

extern void func_sae(void);

const struct test winetest_testlist[] =
{
    { "sae", func_sae },
    { 0, 0 }
};
