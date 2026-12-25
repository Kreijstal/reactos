#define STANDALONE
#include <apitest.h>

extern void func_sprites(void);

const struct test winetest_testlist[] =
{
    { "sprites", func_sprites },
    { 0, 0 }
};
