add_executable(lspci lspci.c)
set_module_type(lspci win32cui UNICODE)
target_link_libraries(lspci conutils)
if(MSVC AND ARCH STREQUAL "i386")
    # Compiler helpers for 64-bit resource lengths on x86.
    target_link_libraries(lspci libcntpr)
endif()
add_importlibs(lspci setupapi advapi32 msvcrt kernel32)
add_cd_file(TARGET lspci DESTINATION reactos/system32 FOR all)
