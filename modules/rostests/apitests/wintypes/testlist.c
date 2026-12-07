#define STANDALONE
#include <apitest.h>
extern void func_DataWriter(void);
const struct test winetest_testlist[] =
{
    { "DataWriter", func_DataWriter },
    { 0, 0 }
};
