
list(APPEND SOURCE
    ConnectionManager.c
    DisabledConnection.c
    NcIsValidConnectionName.c
    testlist.c)

add_executable(netshell_apitest ${SOURCE})
target_link_libraries(netshell_apitest uuid)
set_module_type(netshell_apitest win32cui)
add_importlibs(netshell_apitest ole32 setupapi cfgmgr32 iphlpapi ws2_32 advapi32 msvcrt kernel32)
add_rostests_file(TARGET netshell_apitest)
