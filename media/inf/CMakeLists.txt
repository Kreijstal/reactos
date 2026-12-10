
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

# module name is used for a custom target creation, so we can put any unique name here
add_driver_inf(media_inf ${INF_FILES})

foreach(item ${UTF8_INF_FILES})
    add_cd_file(FILE "${CMAKE_CURRENT_SOURCE_DIR}/${item}" DESTINATION reactos/inf FOR all)
endforeach(item)

# syssetup.inf registers DLLs of many component groups; an image that leaves
# some of them out gets a copy without them (see sdk/cmake/image_config.cmake)
reactos_image_filter_inf(${CMAKE_CURRENT_SOURCE_DIR}/syssetup.inf _syssetup_inf)
add_cd_file(FILE ${_syssetup_inf} DESTINATION reactos/inf FOR all)
