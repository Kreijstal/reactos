
add_executable(dwrite_apitest families.c testlist.c)
target_link_libraries(dwrite_apitest wine uuid)
add_dependencies(dwrite_apitest d3d_idl_headers psdk)
set_module_type(dwrite_apitest win32cui)
add_importlibs(dwrite_apitest dwrite gdi32 user32 msvcrt kernel32)
add_rostests_file(TARGET dwrite_apitest)
