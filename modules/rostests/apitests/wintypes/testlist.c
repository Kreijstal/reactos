#define STANDALONE
#include <apitest.h>
extern void func_DataWriter(void);
extern void func_PropertyValue(void);
const struct test winetest_testlist[] =
{
    { "DataWriter", func_DataWriter },
    { "PropertyValue", func_PropertyValue },
    { 0, 0 }
};
