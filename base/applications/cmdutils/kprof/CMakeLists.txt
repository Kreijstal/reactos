
add_executable(kprof kprof.c kprof.rc)
set_module_type(kprof win32cui UNICODE)
add_importlibs(kprof advapi32 msvcrt kernel32 ntdll)
add_cd_file(TARGET kprof DESTINATION reactos/system32 FOR all)
