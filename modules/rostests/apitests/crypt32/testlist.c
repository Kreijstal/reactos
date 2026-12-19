
#define STANDALONE
#include <apitest.h>

extern void func_CertChainSsl(void);
extern void func_CertEnumSystemStoreLocation(void);
extern void func_CertMachineKey(void);
extern void func_CertPss(void);
extern void func_ProtectData(void);

const struct test winetest_testlist[] =
{
    { "CertChainSsl", func_CertChainSsl },
    { "CertEnumSystemStoreLocation", func_CertEnumSystemStoreLocation },
    { "CertMachineKey", func_CertMachineKey },
    { "CertPss", func_CertPss },
    { "ProtectData", func_ProtectData },

    { 0, 0 }
};
