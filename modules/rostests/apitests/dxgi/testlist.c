#define STANDALONE
#include <apitest.h>

extern void func_multisample(void);
extern void func_present(void);
extern void func_warp(void);

const struct test winetest_testlist[] =
{
    { "multisample", func_multisample },
    { "present", func_present },
    { "warp", func_warp },
    { 0, 0 }
};
