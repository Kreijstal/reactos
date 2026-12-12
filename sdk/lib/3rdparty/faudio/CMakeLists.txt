include(../libernt-source.cmake)
find_port_library(faudio FAudio.h FAudio_PlatformStart FAudio)
if(TARGET faudio)
    return()
endif()
prepare_libernt_source(faudio)

add_definitions(
    -DFAUDIO_WIN32_PLATFORM
    -Dalloca=_alloca)

set(SOURCE
    src/F3DAudio.c
    src/FAPOBase.c
    src/FAPOFX.c
    src/FAPOFX_echo.c
    src/FAPOFX_eq.c
    src/FAPOFX_masteringlimiter.c
    src/FAPOFX_reverb.c
    src/FAudio.c
    src/FAudioFX_reverb.c
    src/FAudioFX_volumemeter.c
    src/FAudio_internal.c
    src/FAudio_internal_simd.c
    src/FAudio_operationset.c)

list(TRANSFORM SOURCE PREPEND "${source_dir}/")
add_library(faudio ${SOURCE} src/FAudio_platform_win32.c)
target_include_directories(faudio PUBLIC "${source_dir}/include" PRIVATE "${source_dir}/src")
target_compile_definitions(faudio PRIVATE $<$<CONFIG:Debug>:NDEBUG>)

if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    target_compile_options(faudio PRIVATE -Wno-unused-variable -Wno-unused-but-set-variable)
elseif(MSVC)
    remove_target_compile_option(faudio "/we4189")
endif()

add_dependencies(faudio psdk)

if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    target_compile_options(faudio PRIVATE -Wno-unused-but-set-variable -Wno-unused-function -Wno-unused-variable)
endif()
