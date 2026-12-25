
add_executable(dcomp_apitest dcomp.c testlist.c)
target_link_libraries(dcomp_apitest wine uuid)
add_dependencies(dcomp_apitest d3d_idl_headers psdk)
set_module_type(dcomp_apitest win32cui)
add_importlibs(dcomp_apitest dcomp d3d11 dxgi user32 gdi32 msvcrt kernel32)
add_rostests_file(TARGET dcomp_apitest)
