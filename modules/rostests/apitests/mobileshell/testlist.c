#define STANDALONE
#include <apitest.h>

extern void func_launcher(void);
extern void func_phoneom(void);

const struct test winetest_testlist[] =
{
    { "launcher", func_launcher },
    { "phoneom", func_phoneom },
    { 0, 0 }
};
