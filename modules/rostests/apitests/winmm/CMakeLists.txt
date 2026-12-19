
list(APPEND SOURCE
    AudioClientKill.c
    AudioEndpoints.c
    waveOutVolume.c)

list(APPEND PCH_SKIP_SOURCE
    testlist.c)

add_executable(winmm_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE})

target_link_libraries(winmm_apitest wine ${PSEH_LIB})
set_module_type(winmm_apitest win32cui)
add_importlibs(winmm_apitest winmm ole32 msvcrt kernel32 ntdll)

add_rostests_file(TARGET winmm_apitest)
