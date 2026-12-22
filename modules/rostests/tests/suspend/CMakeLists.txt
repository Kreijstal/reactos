add_executable(section_suspend section_suspend.c)
set_module_type(section_suspend win32cui)
add_importlibs(section_suspend msvcrt kernel32 ntdll)
add_rostests_file(TARGET section_suspend)
