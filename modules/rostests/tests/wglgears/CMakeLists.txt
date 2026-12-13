add_executable(wglgears wglgears.c)
set_module_type(wglgears win32cui)
add_importlibs(wglgears opengl32 gdi32 user32 msvcrt kernel32)
add_rostests_file(TARGET wglgears)
