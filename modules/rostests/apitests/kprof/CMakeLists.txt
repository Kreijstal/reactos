
add_executable(kprof_apitest sampling.c testlist.c)
set_module_type(kprof_apitest win32cui)
add_importlibs(kprof_apitest advapi32 msvcrt kernel32 ntdll)
add_rostests_file(TARGET kprof_apitest)
