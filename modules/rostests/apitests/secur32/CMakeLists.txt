list(APPEND SOURCE
    CredSsp.c
    NtlmClient.c
    testlist.c)

add_executable(secur32_apitest ${SOURCE})
target_link_libraries(secur32_apitest wine ${PSEH_LIB})
set_module_type(secur32_apitest win32cui)
add_importlibs(secur32_apitest secur32 advapi32 user32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET secur32_apitest)
