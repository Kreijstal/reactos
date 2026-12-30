
list(APPEND SOURCE
    AudioClientKill.c
    AudioEndpoints.c
    AudioFirstOpen.c
    AudioMixing.c
    MixerLibrary.c
    MixerNotify.c
    SysAudio.c
    UsbAudioPin.c
    WdmaudMixer.c
    WdmaudWrite.c
    waveInRecord.c
    waveOutVolume.c)

include_directories(
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs/sound
    ${REACTOS_SOURCE_DIR}/drivers/wdm/audio/legacy/wdmaud)

list(APPEND PCH_SKIP_SOURCE
    testlist.c)

add_executable(winmm_apitest
    ${SOURCE}
    ${PCH_SKIP_SOURCE})

target_link_libraries(winmm_apitest wine mmixer ${PSEH_LIB})
set_module_type(winmm_apitest win32cui)
add_importlibs(winmm_apitest winmm user32 ole32 setupapi ksuser msvcrt kernel32 ntdll)

add_rostests_file(TARGET winmm_apitest)
