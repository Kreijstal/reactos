#define STANDALONE
#include <apitest.h>

extern void func_core(void);
extern void func_windowprops(void);
extern void func_security(void);
extern void func_tokeninfo(void);
extern void func_restart(void);
extern void func_patchimage(void);
extern void func_loopwake(void);
extern void func_c99math(void);
extern void func_chromeapi(void);
extern void func_chromepipechild(void);

const struct test winetest_testlist[] =
{
    { "core", func_core },
    { "windowprops", func_windowprops },
    { "security", func_security },
    { "tokeninfo", func_tokeninfo },
    { "restart", func_restart },
    { "patchimage", func_patchimage },
    { "loopwake", func_loopwake },
    { "c99math", func_c99math },
    { "chromeapi", func_chromeapi },
    { "chromepipechild", func_chromepipechild },
    { 0, 0 }
};
