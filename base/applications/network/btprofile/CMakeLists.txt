add_executable(btprofile main.c obex.c control.c le.c)
remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT})
target_compile_definitions(btprofile PRIVATE _WIN32_WINNT=0x0A00)
target_include_directories(btprofile BEFORE PRIVATE
    "${REACTOS_SOURCE_DIR}/dll/win32/bluetoothapis/classic"
    "${REACTOS_SOURCE_DIR}/drivers/bluetooth/libernt/include")
set_module_type(btprofile win32cui UNICODE)
add_importlibs(btprofile bluetoothapis setupapi cfgmgr32 msvcrt kernel32 ntdll)
add_cd_file(TARGET btprofile DESTINATION reactos/system32 FOR all)
