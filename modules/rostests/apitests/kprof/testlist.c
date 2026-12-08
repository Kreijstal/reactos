#define STANDALONE
#include <apitest.h>

extern void func_sampling(void);

const struct test winetest_testlist[] =
{
    { "sampling", func_sampling },
    { 0, 0 }
};
