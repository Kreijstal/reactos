#define STANDALONE
#include <apitest.h>

extern void func_CredSsp(void);
extern void func_CredSspServer(void);
extern void func_NtlmClient(void);
extern void func_NtlmServer(void);
extern void func_S4ULogon(void);
extern void func_SchannelServer(void);

const struct test winetest_testlist[] =
{
    { "CredSsp", func_CredSsp },
    { "CredSspServer", func_CredSspServer },
    { "NtlmClient", func_NtlmClient },
    { "NtlmServer", func_NtlmServer },
    { "S4ULogon", func_S4ULogon },
    { "SchannelServer", func_SchannelServer },

    { 0, 0 }
};
