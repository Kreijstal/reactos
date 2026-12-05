#define STANDALONE
#include <apitest.h>

extern void func_RdpPeer(void);
extern void func_RdpProtocol(void);

const struct test winetest_testlist[] =
{
    { "RdpPeer", func_RdpPeer },
    { "RdpProtocol", func_RdpProtocol },
    { 0, 0 }
};

