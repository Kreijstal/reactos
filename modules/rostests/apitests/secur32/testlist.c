#define STANDALONE
#include <apitest.h>

extern void func_CredSsp(void);
extern void func_NtlmClient(void);
extern void func_S4ULogon(void);

const struct test winetest_testlist[] =
{
    { "CredSsp", func_CredSsp },
    { "NtlmClient", func_NtlmClient },
    { "S4ULogon", func_S4ULogon },

    { 0, 0 }
};
