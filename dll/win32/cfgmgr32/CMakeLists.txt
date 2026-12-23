if(BLUETOOTH AND DLL_EXPORT_VERSION LESS 0x602)
    # Backport only the two CM callbacks for the optional pairing driver.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cfgmgr32.spec")
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cfgmgr32.spec" cfg_spec)
    string(REPLACE "-version=0x602+ CM_Register_Notification" "CM_Register_Notification" cfg_spec "${cfg_spec}")
    string(REPLACE "-version=0x602+ CM_Unregister_Notification" "CM_Unregister_Notification" cfg_spec "${cfg_spec}")
    # file(CONFIGURE) needs CMake 3.18. Write the file only if it changes.
    set(cfg_old "")
    if(EXISTS "${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32_bt.spec")
        file(READ "${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32_bt.spec" cfg_old)
    endif()
    if(NOT cfg_old STREQUAL cfg_spec)
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32_bt.spec" "${cfg_spec}")
    endif()
    file(RELATIVE_PATH bt_spec "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32_bt.spec")
    spec2def(cfgmgr32.dll ${bt_spec} ADD_IMPORTLIB)
else()
    spec2def(cfgmgr32.dll cfgmgr32.spec ADD_IMPORTLIB)
endif()

list(APPEND SOURCE
    notification.c
    cfgmgr32.rc
    ${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32_stubs.c
    ${CMAKE_CURRENT_BINARY_DIR}/cfgmgr32.def)

add_library(cfgmgr32 MODULE ${SOURCE})

set_module_type(cfgmgr32 win32dll)
add_importlibs(cfgmgr32 setupapi msvcrt kernel32 ntdll)
add_cd_file(TARGET cfgmgr32 DESTINATION reactos/system32 FOR all)
if(BLUETOOTH)
    target_compile_definitions(cfgmgr32 PRIVATE BLUETOOTH)
    target_sources(cfgmgr32 PRIVATE bthnotify.c)
endif()
