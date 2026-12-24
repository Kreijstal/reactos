#define STANDALONE
#include <apitest.h>

extern void func_Ed25519(void);

const struct test winetest_testlist[] =
{
    { "Ed25519", func_Ed25519 },
    { 0, 0 }
};
