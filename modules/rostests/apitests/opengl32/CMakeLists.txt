

add_subdirectory(wddmicd)

add_executable(opengl32_apitest icd.c makecurrent.c multimon.c multisample.c sw_extensions.c sw_pixelformat.c wddm_icd.c testlist.c)
target_link_libraries(opengl32_apitest wine)
set_module_type(opengl32_apitest win32cui)
add_importlibs(opengl32_apitest opengl32 gdi32 user32 advapi32 msvcrt kernel32)
add_rostests_file(TARGET opengl32_apitest)
