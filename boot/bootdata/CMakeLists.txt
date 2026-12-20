
add_subdirectory(packages)

# Setup settings file.
#
# On amd64 with a WoW64 guest build, register the dedicated wow64.cab (built in
# boot/CMakeLists.txt) in the installer's [Cabinets] list so the 32-bit guest
# image is deployed into the installed system's SysWOW64. The line is gated by
# architecture because the cabinet only exists for that configuration; other
# targets get a harmless comment instead of a dangling cabinet reference.
set(_wow64_cab FALSE)
if(ARCH STREQUAL "amd64" AND REACTOS_WOW64_GUEST_DIR)
    file(GLOB _wow64_lst "${REACTOS_WOW64_GUEST_DIR}/boot/livecd.*.lst")
    if(_wow64_lst)
        set(_wow64_cab TRUE)
    endif()
endif()
if(_wow64_cab)
    set(WOW64_CABINET_LINE "Cabinet = wow64.cab")
else()
    set(WOW64_CABINET_LINE "; (no WoW64 installer cabinet for this architecture)")
endif()
if(ARCH STREQUAL "arm64")
    set(FLOPPY_BOOT_DRIVER_LINE "; floppy.sys disabled on ARM64")
    set(BTRFS_BOOT_DRIVER_LINE "; btrfs.sys disabled on ARM64 setup")
else()
    set(FLOPPY_BOOT_DRIVER_LINE "floppy.sys   = 1,,,,,,x,4,,,,1,4")
    set(BTRFS_BOOT_DRIVER_LINE "btrfs.sys    = 1,,,,,,x,4,,,,1,4")
endif()
if(ARCH STREQUAL "amd64" AND _WINKD_ AND DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    # kdnet.dll imports its NIC module as kdstub.dll; FreeLoader picks the
    # module (kd_02_<PCI vendor>.dll) or falls back to kdstub.dll itself.
    string(CONCAT KDNET_SETUP_LINE
        "kdnet.dll    = 1,,,,,,,2,,,,1,2\n"
        "kdstub.dll   = 1,,,,,,,2,,,,1,2\n"
        "kd_02_10ec.dll = 1,,,,,,,2,,,,1,2\n"
        "kd_02_8086.dll = 1,,,,,,,2,,,,1,2")
else()
    set(KDNET_SETUP_LINE "; kdnet.dll is available in AMD64 NT10 WinKD builds")
endif()
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    # ConDrv is shipped outside reactos.cab. Setup must copy it explicitly.
    set(CONDRV_SETUP_LINE "condrv.sys   = 1,,,,,,,4,,,,1,4")
else()
    set(CONDRV_SETUP_LINE "")
endif()
if(_WINKD_ AND (ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64"))
    set(KDUSB_SETUP_LINE "kdusb.dll    = 1,,,,,,,2,,,,1,2")
else()
    set(KDUSB_SETUP_LINE "; kdusb.dll is available in x86 and AMD64 WinKD builds")
endif()
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/txtsetup.sif ${CMAKE_CURRENT_BINARY_DIR}/txtsetup.sif @ONLY)
add_cd_file(FILE ${CMAKE_CURRENT_BINARY_DIR}/txtsetup.sif DESTINATION reactos NO_CAB FOR bootcd regtest)

add_custom_target(converted_caroots_inf DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/caroots.inf)
utf16le_convert(${CMAKE_CURRENT_SOURCE_DIR}/caroots.inf ${CMAKE_CURRENT_BINARY_DIR}/caroots.inf)
add_cd_file(TARGET converted_caroots_inf FILE ${CMAKE_CURRENT_BINARY_DIR}/caroots.inf DESTINATION reactos NO_CAB FOR bootcd regtest)

# Common hives
add_registry_inf(
    hivecls.inf
    hivedef.inf
    hivesft.inf
    hivesys.inf
    hivebcd.inf)

if(DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    add_registry_inf(condrv.inf)
endif()

# hivesys_<arch>.inf is added by create_registry_hives, after every other
# registry INF, so the architecture's overrides are not undone by them

# Service Pack (CSDVersion) value, generated from REACTOS_TARGET_CSDVERSION so
# it is configurable per target at CMake time instead of being hardcoded.
configure_file(csdversion.inf.in ${CMAKE_CURRENT_BINARY_DIR}/csdversion.inf @ONLY)
add_registry_inf(${CMAKE_CURRENT_BINARY_DIR}/csdversion.inf)

# Regtest
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/bootcdregtest/regtest.cmd DESTINATION reactos/bin FOR all)

# autorun.inf
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/autorun.inf DESTINATION root NO_CAB FOR bootcd)

# icon.ico
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/icon.ico DESTINATION root NO_CAB FOR bootcd)

# readme.txt
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/readme.txt DESTINATION root NO_CAB FOR bootcd)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/readme.txt DESTINATION reactos FOR all)

## NOTE: The root setup.exe file is a renamed welcome.exe for BootCD purposes.
# welcome.exe optional custom configuration (only for LiveImage)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/welcome_config/)
    # Copy the main configuration file
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/welcome_config/welcome.ini DESTINATION reactos NO_CAB FOR livecd)

    # Convert the translation files (name format: xx-YY.ini) into UTF-16
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/welcome_config)
    file(GLOB I18N_FILES RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/welcome_config/ ${CMAKE_CURRENT_SOURCE_DIR}/welcome_config/*-*.ini)
    foreach(_file ${I18N_FILES})
        set(_converted_file ${CMAKE_CURRENT_BINARY_DIR}/welcome_config/${_file})
        set(_source_file ${CMAKE_CURRENT_SOURCE_DIR}/welcome_config/${_file})
        utf16le_convert(${_source_file} ${_converted_file})
        add_cd_file(TARGET converted_welcome_i18n_files FILE ${_converted_file} DESTINATION reactos/welcome NO_CAB NAME_ON_CD ${_file} FOR livecd)
        list(APPEND _converted_welcome_i18n_files ${_converted_file})
    endforeach(_file)
    add_custom_target(converted_welcome_i18n_files DEPENDS ${_converted_welcome_i18n_files})
endif()

# freeldr.ini
if(KDBG AND _WINKD_)
    set(KDNET_BOOT_HOST_MAC_OPTION "")
    if(NOT KDNET_BOOT_HOST_MAC STREQUAL "")
        set(KDNET_BOOT_HOST_MAC_OPTION "/HOSTMAC=${KDNET_BOOT_HOST_MAC}")
    endif()
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/dualdebug.ini.in
                   ${CMAKE_CURRENT_BINARY_DIR}/dualdebug.ini @ONLY)
    add_cd_file(FILE ${CMAKE_CURRENT_BINARY_DIR}/dualdebug.ini DESTINATION root NO_CAB NAME_ON_CD freeldr.ini FOR bootcd)
else()
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/bootcd.ini DESTINATION root NO_CAB NAME_ON_CD freeldr.ini FOR bootcd)
endif()
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/bootcd_regtest.ini DESTINATION root NO_CAB NAME_ON_CD freeldr.ini FOR regtest)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/kmtestcd/kmtestcd.ini DESTINATION root NO_CAB NAME_ON_CD freeldr.ini FOR kmtestcd)

# Unattend
# The image configuration can set answer-file values ([unattend] sections)
reactos_image_unattend_inf(${CMAKE_CURRENT_SOURCE_DIR}/bootcd/unattend.inf _bootcd_unattend_inf)
add_cd_file(FILE ${_bootcd_unattend_inf} DESTINATION reactos NO_CAB FOR bootcd)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/bootcdregtest/unattend.inf DESTINATION reactos NO_CAB FOR regtest)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/livecd/unattend.inf DESTINATION reactos NO_CAB FOR livecd)

# LiveImage shortcuts
#
# ALL, because the .lnk files are outputs of custom commands that nothing else
# depends on: without it a plain `ninja` leaves them unbuilt, and anything that
# consumes the livecd file list without building the livecd image itself sees a
# manifest entry with no source behind it.
add_custom_target(livecd_links ALL)
function(add_livecd_shortcut name path)
    # Only handle DESTINATION; transfer all the other parameters verbatim to add_link()
    cmake_parse_arguments(_shortcut "" "" "DESTINATION" ${ARGN})
    if(NOT _shortcut_DESTINATION)
        message(FATAL_ERROR "You must provide at least one destination")
    endif()

    add_link(${name} ${path} ${_shortcut_UNPARSED_ARGUMENTS})
    # Only on CMake 3.20+: target_sources(livecd_links PRIVATE ...)
    set_property(TARGET livecd_links APPEND PROPERTY SOURCES "${CMAKE_CURRENT_BINARY_DIR}/${name}.lnk")

    foreach(dest ${_shortcut_DESTINATION})
        add_cd_file(FILE "${CMAKE_CURRENT_BINARY_DIR}/${name}.lnk"
                    TARGET livecd_links
                    DESTINATION ${dest}
                    FOR livecd)
    endforeach()
endfunction()

# Win32: Use pseudo-escape hacks to work-around variables expansion by CMD.EXE
if(CMAKE_HOST_WIN32)
    macro(cmdenvvar var name used_in_quotes)
        if(${used_in_quotes})
            set(${var} "%^${name}^%") # The name itself is surrounded by '^'
        else()
            set(${var} "^%${name}^%") # The '%' are pseudo-escaped to '^%'
        endif()
    endmacro()
else()
    macro(cmdenvvar var name used_in_quotes)
        set(${var} "%${name}%")
    endmacro()
endif()

cmdenvvar(envvar_systemroot "SystemRoot" FALSE)
cmdenvvar(envvar_homedrive  "HOMEDRIVE"  FALSE)
cmdenvvar(envvar_homepath   "HOMEPATH"   FALSE)

## NOTE: What would be nice is to create this list using /media/inf/shortcuts.inf
## and taking their default english translation!

set(dir_allusers_desktop        "Users/Public/Desktop")
set(dir_startmenu_programs      "ProgramData/Microsoft/Windows/Start Menu/Programs")
set(dir_startmenu_admintools    "${dir_startmenu_programs}/Administrative Tools")
set(dir_startmenu_accessories   "${dir_startmenu_programs}/Accessories")
set(dir_startmenu_games         "${dir_startmenu_programs}/Games")
set(dir_startmenu_accessibility "${dir_startmenu_accessories}/Accessibility")
set(dir_startmenu_comms         "${dir_startmenu_accessories}/Communications")
set(dir_startmenu_entertainment "${dir_startmenu_accessories}/Entertainment")
set(dir_startmenu_systemtools   "${dir_startmenu_accessories}/System Tools")
set(dir_quicklaunch             "Users/Default/AppData/Roaming/Microsoft/Internet Explorer/Quick Launch")

cmdenvvar(envvar_systemdrive "SystemDrive" TRUE)
cmdenvvar(envvar_archdir     "PROCESSOR_ARCHITECTURE:x86=I386" TRUE)
add_livecd_shortcut("Install ReactOS"
    "shell:system\\cmd.exe"
    CMDLINE_ARGS "/D /E:ON /C \"start ${envvar_systemdrive}\\${envvar_archdir}\\reactos.exe\""
    ICON "${envvar_systemroot}\\system32\\msiexec.exe"
    MINIMIZE
    DESTINATION "${dir_allusers_desktop}")

add_livecd_shortcut("Read Me"
    "shell:windows\\readme.txt"
    ICON "${envvar_systemroot}\\system32\\shell32.dll" ICON_INDEX -152
    DESTINATION "${dir_allusers_desktop}")
add_livecd_shortcut("ReactOS Explorer"
    "shell:windows\\explorer.exe" ICON_INDEX 1
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_programs}" "${dir_quicklaunch}")
# Mirrors shortcuts.inf,[ProgramShortcuts].  On a LiveCD the syssetup
# [Finalize] section that would normally place iexplore.exe never runs, so the
# file is shipped straight to "Program Files\Internet Explorer" by
# base/applications/iexplore/CMakeLists.txt and this shortcut points there.
add_livecd_shortcut("Wine Internet Explorer"
    "shell:programfiles\\Internet Explorer\\iexplore.exe" ICON_INDEX 0
    DESTINATION "${dir_allusers_desktop}" "${dir_startmenu_programs}")
add_livecd_shortcut("Command Prompt"
    "shell:system\\cmd.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_allusers_desktop}" "${dir_startmenu_accessories}" "${dir_quicklaunch}")
add_livecd_shortcut("Device Manager"
    "shell:system\\devmgmt.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_admintools}")
add_livecd_shortcut("Event Viewer"
    "shell:system\\eventvwr.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_admintools}")
add_livecd_shortcut("Service Manager"
    "shell:system\\servman.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_admintools}")
add_livecd_shortcut("System Configuration"
    "shell:system\\msconfig.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_admintools}")
add_livecd_shortcut("Accessibility Utility Manager"
    "shell:system\\utilman.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_accessibility}")
add_livecd_shortcut("Magnify"
    "shell:system\\magnify.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_accessibility}")
add_livecd_shortcut("On-Screen Keyboard"
    "shell:system\\osk.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_accessibility}")
add_livecd_shortcut("Remote Desktop Connection"
    "shell:system\\mstsc.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_comms}")
add_livecd_shortcut("Wireless Networks"
    "shell:system\\wlanui.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_comms}")
add_livecd_shortcut("Multimedia Player"
    "shell:system\\mplay32.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_entertainment}")
add_livecd_shortcut("Sound Recorder"
    "shell:system\\sndrec32.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_entertainment}")
add_livecd_shortcut("Volume Control"
    "shell:system\\sndvol32.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_entertainment}")
add_livecd_shortcut("Character Map"
    "shell:system\\charmap.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("Clipboard Viewer"
    "shell:system\\clipbrd.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("Keyboard Layout Switcher"
    "shell:system\\kbswitch.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("ReactX Diagnostic"
    "shell:system\\dxdiag.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("Registry Editor"
    "shell:windows\\regedit.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("Task Manager"
    "shell:system\\taskmgr.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_systemtools}")
add_livecd_shortcut("Calculator"
    "shell:system\\calc.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_accessories}")
add_livecd_shortcut("Paint"
    "shell:system\\mspaint.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_accessories}")
add_livecd_shortcut("Notepad"
    "shell:system\\notepad.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_accessories}")
add_livecd_shortcut("WordPad"
    "shell:system\\wordpad.exe" ICON_INDEX 0
    WORKDIR "${envvar_homedrive}${envvar_homepath}"
    DESTINATION "${dir_startmenu_accessories}")
add_livecd_shortcut("Solitaire"
    "shell:system\\sol.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_games}")
add_livecd_shortcut("Spider Solitaire"
    "shell:system\\spider.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_games}")
add_livecd_shortcut("WineMine"
    "shell:system\\winmine.exe" ICON_INDEX 0
    DESTINATION "${dir_startmenu_games}")
