
#define STANDALONE
#include <apitest.h>

extern void func_AdapterDescription(void);
extern void func_AddressIndex(void);
extern void func_ArpTool(void);
extern void func_ConnectionName(void);
extern void func_DuplicateAddress(void);
extern void func_GetAdaptersAddresses(void);
extern void func_GetExtendedTcpTable(void);
extern void func_GetExtendedUdpTable(void);
extern void func_GetInterfaceName(void);
extern void func_GetNetworkParams(void);
extern void func_GetOwnerModuleFromTcpEntry(void);
extern void func_GetOwnerModuleFromUdpEntry(void);
extern void func_icmp(void);
extern void func_IcmpFlood(void);
extern void func_InterfaceChange(void);
extern void func_IpForwardEntry(void);
extern void func_IpHelperV2(void);
extern void func_NotifyIpInterfaceChange(void);
extern void func_PacketCounters(void);
extern void func_PersistentRoutes(void);
extern void func_RenewAddress(void);
extern void func_RouteChange(void);
extern void func_RouteChoice(void);
extern void func_RenewCancel(void);
extern void func_RouteMetric(void);
extern void func_RouteTool(void);
extern void func_SendARP(void);
extern void func_TcpQuery(void);

const struct test winetest_testlist[] =
{
    { "AdapterDescription",         func_AdapterDescription },
    { "AddressIndex",               func_AddressIndex },
    { "ArpTool",                    func_ArpTool },
    { "ConnectionName",             func_ConnectionName },
    { "DuplicateAddress",         func_DuplicateAddress },
    { "GetAdaptersAddresses",       func_GetAdaptersAddresses },
    { "GetExtendedTcpTable",        func_GetExtendedTcpTable },
    { "GetExtendedUdpTable",        func_GetExtendedUdpTable },
    { "GetInterfaceName",           func_GetInterfaceName },
    { "GetNetworkParams",           func_GetNetworkParams },
    { "GetOwnerModuleFromTcpEntry", func_GetOwnerModuleFromTcpEntry },
    { "GetOwnerModuleFromUdpEntry", func_GetOwnerModuleFromUdpEntry },
    { "icmp",                       func_icmp },
    { "IcmpFlood",                  func_IcmpFlood },
    { "InterfaceChange",            func_InterfaceChange },
    { "IpForwardEntry",             func_IpForwardEntry },
    { "IpHelperV2",                 func_IpHelperV2 },
    { "NotifyIpInterfaceChange",    func_NotifyIpInterfaceChange },
    { "PacketCounters",             func_PacketCounters },
    { "PersistentRoutes",           func_PersistentRoutes },
    { "RenewAddress",               func_RenewAddress },
    { "RouteChange",                func_RouteChange },
    { "RouteChoice",                func_RouteChoice },
    { "RenewCancel",                func_RenewCancel },
    { "RouteMetric",                func_RouteMetric },
    { "RouteTool",                  func_RouteTool },
    { "SendARP",                    func_SendARP },
    { "TcpQuery",                   func_TcpQuery },

    { 0, 0 }
};

