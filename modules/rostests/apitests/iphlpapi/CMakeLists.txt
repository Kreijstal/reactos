
list(APPEND SOURCE
    AddressIndex.c
    ArpTool.c
    ConnectionName.c
    GetAdaptersAddresses.c
    GetExtendedTcpTable.c
    GetExtendedUdpTable.c
    GetInterfaceName.c
    GetNetworkParams.c
    GetOwnerModuleFromTcpEntry.c
    GetOwnerModuleFromUdpEntry.c
    icmp.c
    IcmpFlood.c
    IpForwardEntry.c
    IpHelperV2.c
    NotifyIpInterfaceChange.c
    PersistentRoutes.c
    RenewAddress.c
    RouteChange.c
    RouteTool.c
    SendARP.c
    TcpQuery.c
    testlist.c)

add_executable(iphlpapi_apitest ${SOURCE})
target_link_libraries(iphlpapi_apitest wine ${PSEH_LIB})
set_module_type(iphlpapi_apitest win32cui)
add_importlibs(iphlpapi_apitest iphlpapi ws2_32 advapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET iphlpapi_apitest)
