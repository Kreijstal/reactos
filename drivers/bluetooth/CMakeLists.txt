option(LIBERNT_BLUETOOTH "Use the external LiberNT Bluetooth USB and A2DP stack" OFF)

# Standalone GPL-3.0-or-later codec. Do not link it into fbtusb.
add_subdirectory(btha2dp EXCLUDE_FROM_ALL)

if(LIBERNT_BLUETOOTH)
    add_subdirectory(libernt)
else()
    add_subdirectory(fbtusb)
endif()
