
add_subdirectory(beep)
add_subdirectory(bootvid)
add_subdirectory(condrv)

if(_WINKD_)
    add_subdirectory(kdcom)
    if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
        add_subdirectory(kdgdb)
        add_subdirectory(kdvm)
    endif()
else()
    add_subdirectory(kdrosdbg)
    if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
        add_subdirectory(kdvm)
    endif()
endif()
add_subdirectory(kdstub)
if(ARCH STREQUAL "amd64")
    add_subdirectory(kprofdrv)
endif()

# KDNET: the generic transport plus the per-NIC extensibility modules that
# FreeLoader binds to it as kdstub.dll (kd_<PCI class>_<PCI vendor>.dll).
# The extensibility interface is Windows 10's: it passes the NT10 layout of
# DEBUG_DEVICE_DESCRIPTOR, which older targets do not have.
if(ARCH STREQUAL "amd64" AND _WINKD_ AND DLL_EXPORT_VERSION GREATER_EQUAL 0x0A00)
    add_subdirectory(kdnet)
    add_subdirectory(kd_02_10ec)
    add_subdirectory(kd_02_8086)
endif()

option(KDUSB_PACKET "Use the native USB KD packet transport with EHCI fallback" OFF)
if(_WINKD_ AND (ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64" OR
                (ARCH STREQUAL "arm64" AND KDUSB_PACKET)))
    add_subdirectory(kdusb)
endif()

if(NOT ARCH STREQUAL "arm")
add_subdirectory(nmidebug)
endif()
add_subdirectory(null)

# Debug-only: hands arbitrary MMIO, DMA and PCI config access to user mode.
# Off by default and must never be enabled in a build other people will run.
if(ENABLE_ROSPOKE)
    add_subdirectory(rospoke)
endif()
