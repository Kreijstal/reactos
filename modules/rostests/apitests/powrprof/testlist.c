
#define STANDALONE
#include <apitest.h>

extern void func_battery(void);
extern void func_power(void);
extern void func_scheme(void);

const struct test winetest_testlist[] =
{
    { "battery", func_battery },
    { "power", func_power },
    { "scheme", func_scheme },
    { 0, 0 }
};
