#define STANDALONE
#include <apitest.h>

extern void func_CredSsp(void);
extern void func_NtlmClient(void);

const struct test winetest_testlist[] =
{
    { "CredSsp", func_CredSsp },
    { "NtlmClient", func_NtlmClient },

    { 0, 0 }
};
