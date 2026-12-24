#define STANDALONE
#include <apitest.h>

extern void func_Ed25519(void);
extern void func_RsaVerify(void);

const struct test winetest_testlist[] =
{
    { "Ed25519", func_Ed25519 },
    { "RsaVerify", func_RsaVerify },
    { 0, 0 }
};
