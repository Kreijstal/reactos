
list(APPEND SOURCE
    SamRemoveMemberFromForeignDomain.c
    testlist.c)

add_executable(samlib_apitest ${SOURCE})
target_link_libraries(samlib_apitest wine ${PSEH_LIB})
set_module_type(samlib_apitest win32cui)
add_importlibs(samlib_apitest samlib advapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET samlib_apitest)
