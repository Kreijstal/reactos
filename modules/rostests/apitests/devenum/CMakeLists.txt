
add_executable(devenum_apitest
    VideoCapture.c
    testlist.c)

target_link_libraries(devenum_apitest wine strmiids uuid)
set_module_type(devenum_apitest win32cui)
add_importlibs(devenum_apitest ole32 oleaut32 msvcrt kernel32 ntdll)
add_dependencies(devenum_apitest dxsdk)

add_rostests_file(TARGET devenum_apitest)
