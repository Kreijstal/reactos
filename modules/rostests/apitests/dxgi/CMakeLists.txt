
list(APPEND SOURCE
    context.c
    multisample.c
    nomemory.c
    present.c
    warp.c)

list(APPEND PCH_SKIP_SOURCE
    testlist.c)

add_executable(dxgi_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE})

target_link_libraries(dxgi_apitest wine uuid)
add_dependencies(dxgi_apitest d3d_idl_headers)
set_module_type(dxgi_apitest win32cui)
add_importlibs(dxgi_apitest d3d11 dxgi user32 gdi32 msvcrt kernel32)
add_rostests_file(TARGET dxgi_apitest)
