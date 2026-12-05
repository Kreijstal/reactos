#define STANDALONE
#include <apitest.h>

extern void func_CallId(void);
extern void func_RpcMgmtWaitServerListen(void);

const struct test winetest_testlist[] =
{
    { "CallId", func_CallId },
    { "RpcMgmtWaitServerListen", func_RpcMgmtWaitServerListen },
    { 0, 0 }
};
