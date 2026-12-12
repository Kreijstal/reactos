
list(APPEND INF_FILES
    audio.inf
    battery.inf
    bda.inf
    bth.inf
    c_image.inf
    display.inf
    fdc.inf
    flpydisk.inf
    hal.inf
    hdc.inf
    input.inf
    keyboard.inf
    ks.inf
    kscaptur.inf
    legcydrv.inf
    machine.inf
    monitor.inf
    msmouse.inf
    ndisuio.inf
    NET_NIC.inf
    nettcpip.inf
    ports.inf
    scsi.inf
    shortcuts.inf
    unknown.inf
    usb.inf
    usbport.inf
    volume.inf
    wdmaudio.inf
    wmiacpi.inf)

list(APPEND UTF8_INF_FILES
    defltwk.inf
    font.inf
    intl.inf
    layout.inf)

# The telephony stack (msril.sys) is built for NT 10 targets only
if(DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    list(APPEND INF_FILES telephony.inf)
endif()

if(ENABLE_AFUNIX)
    # Network setup writes the initial catalog independently of LiveCD.
    # Append the same provider after TCP/IP, only for opted-in images.
    list(REMOVE_ITEM INF_FILES nettcpip.inf)
    set(_catalog ${CMAKE_SOURCE_DIR}/drivers/network/afunix/catalog.inf)
    set(_tcpip ${CMAKE_CURRENT_SOURCE_DIR}/nettcpip.inf)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_catalog} ${_tcpip})
    file(READ "${_tcpip}" _install)
    file(READ "${_catalog}" _provider)
    string(REPLACE "[AddReg]" "[Afunix_AddReg]" _provider "${_provider}")
    string(REPLACE "AddReg = TCPIP_AddReg_Global.NT" "AddReg = TCPIP_AddReg_Global.NT, Afunix_AddReg"
                   _install "${_install}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/tcpip-unix.inf"
         CONTENT "${_install}\n${_provider}" @ONLY NEWLINE_STYLE CRLF)
    utf16le_convert(${CMAKE_CURRENT_BINARY_DIR}/tcpip-unix.inf ${CMAKE_CURRENT_BINARY_DIR}/nettcpip.inf)
    add_custom_target(afunix_net_inf DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nettcpip.inf)
    add_cd_file(FILE ${CMAKE_CURRENT_BINARY_DIR}/nettcpip.inf TARGET afunix_net_inf DESTINATION reactos/inf FOR all)
endif()

if(LIBERNT_BLUETOOTH)
    # The alternative stack supplies its own USB radio binding.
    list(REMOVE_ITEM INF_FILES bth.inf)
endif()

# module name is used for a custom target creation, so we can put any unique name here
add_driver_inf(media_inf ${INF_FILES})

foreach(item ${UTF8_INF_FILES})
    add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/${item}" DESTINATION reactos/inf FOR all)
endforeach(item)

# syssetup.inf registers DLLs of many component groups; an image that leaves
# some of them out gets a copy without them (see sdk/cmake/image_config.cmake)
set(_syssetup_source "${CMAKE_CURRENT_SOURCE_DIR}/syssetup.inf")
if(ENABLE_XAUDIO2 OR ENABLE_MEDIA_FOUNDATION)
    # Register only the optional COM servers shipped
    # by this image, leaving image filtering to remove excluded modules.
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_syssetup_source}")
    file(READ "${_syssetup_source}" _inf)
    set(_registration "[OleControlDlls]")
    if(ENABLE_XAUDIO2)
        foreach(_version RANGE 0 7)
            string(APPEND _registration "\n11,,xaudio2_${_version}.dll,1")
        endforeach()
    endif()
    if(ENABLE_MEDIA_FOUNDATION)
        foreach(_module evr mf mfplay mfreadwrite mfsrcsnk)
            string(APPEND _registration "\n11,,${_module}.dll,1")
        endforeach()
    endif()
    string(REPLACE "[OleControlDlls]" "${_registration}" _inf "${_inf}")
    string(REPLACE "\n" "\r\n" _inf "${_inf}")
    set(_syssetup_source "${CMAKE_CURRENT_BINARY_DIR}/syssetup.inf")
    file(WRITE "${_syssetup_source}" "${_inf}")
endif()
reactos_image_filter_inf("${_syssetup_source}" _syssetup_inf)
add_cd_file(FILE ${_syssetup_inf} DESTINATION reactos/inf FOR all)
