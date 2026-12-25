#define STANDALONE
#include <apitest.h>

extern void func_dcomp(void);

const struct test winetest_testlist[] =
{
    { "dcomp", func_dcomp },
    { 0, 0 }
};
