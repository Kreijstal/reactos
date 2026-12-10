
add_executable(lxcore_apitest lxrun.c testlist.c)
target_link_libraries(lxcore_apitest wine)
set_module_type(lxcore_apitest win32cui)
add_importlibs(lxcore_apitest msvcrt kernel32 ntdll)
add_rostests_file(TARGET lxcore_apitest)
