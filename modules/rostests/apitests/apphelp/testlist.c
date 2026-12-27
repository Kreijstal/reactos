/* Automatically generated file; DO NOT EDIT!! */

#define STANDALONE
#include <wine/test.h>

extern void func_apphelp(void);
extern void func_db(void);
extern void func_env(void);
extern void func_layerapi(void);
extern void func_lowmemory(void);
extern void func_register(void);

const struct test winetest_testlist[] =
{
    { "apphelp", func_apphelp },
    { "db", func_db },
    { "env", func_env },
    { "layerapi", func_layerapi },
    { "lowmemory", func_lowmemory },
    { "register", func_register },
    { 0, 0 }
};
