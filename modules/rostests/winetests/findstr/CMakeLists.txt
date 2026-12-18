
add_executable(findstr_winetest findstr.c testlist.c)
set_module_type(findstr_winetest win32cui)
add_importlibs(findstr_winetest msvcrt kernel32)
add_rostests_file(TARGET findstr_winetest)
