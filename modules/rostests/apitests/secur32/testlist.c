#define STANDALONE
#include <apitest.h>

extern void func_NtlmClient(void);

const struct test winetest_testlist[] =
{
    { "NtlmClient", func_NtlmClient },

    { 0, 0 }
};
