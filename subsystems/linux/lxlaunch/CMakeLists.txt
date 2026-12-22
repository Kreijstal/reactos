
add_library(lxlaunch STATIC lxlaunch.c account.c resolv.c)
add_dependencies(lxlaunch psdk)
add_importlibs(lxlaunch advapi32 iphlpapi msvcrt kernel32 ntdll)

# The console virtual terminal modes are NTDDI_WIN10_RS1
if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(lxlaunch PRIVATE -UNTDDI_VERSION -DNTDDI_VERSION=0x0A000005)
else()
    target_compile_definitions(lxlaunch PRIVATE NTDDI_VERSION=0x0A000005)
endif()
