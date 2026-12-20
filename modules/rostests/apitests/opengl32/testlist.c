
#define STANDALONE
#include <wine/test.h>

extern void func_icd(void);
extern void func_makecurrent(void);
extern void func_multimon(void);
extern void func_multisample(void);
extern void func_sw_extensions(void);
extern void func_sw_pixelformat(void);
extern void func_wddm_icd(void);

const struct test winetest_testlist[] =
{
    { "icd", func_icd },
    { "makecurrent", func_makecurrent },
    { "multimon", func_multimon },
    { "multisample", func_multisample },
    { "sw_extensions", func_sw_extensions },
    { "sw_pixelformat", func_sw_pixelformat },
    { "wddm_icd", func_wddm_icd },

    { 0, 0 }
};
