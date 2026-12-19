list(APPEND SOURCE
    CredSsp.c
    CredSspServer.c
    Kerberos.c
    Negotiate.c
    NtlmClient.c
    NtlmServer.c
    S4ULogon.c
    SchannelServer.c
    testlist.c)

add_executable(secur32_apitest ${SOURCE})
# S4ULogon: MSV1_0_S4U_LOGON
remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT})
add_definitions(-D_WIN32_WINNT=0x0600)
target_link_libraries(secur32_apitest wine ${PSEH_LIB})
set_module_type(secur32_apitest win32cui)
add_importlibs(secur32_apitest secur32 crypt32 advapi32 netapi32 user32 ws2_32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET secur32_apitest)
