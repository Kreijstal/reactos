#define STANDALONE
#include <apitest.h>

extern void func_AnswerCache(void);
extern void func_DnsQuery(void);
extern void func_NegativeCache(void);

const struct test winetest_testlist[] =
{
    { "AnswerCache", func_AnswerCache },
    { "DnsQuery", func_DnsQuery },
    { "NegativeCache", func_NegativeCache },
    { 0, 0 }
};
