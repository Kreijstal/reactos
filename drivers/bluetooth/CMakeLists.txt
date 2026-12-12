
add_subdirectory(fbtusb)

# Standalone GPL-3.0-or-later codec. Do not link it into fbtusb.
add_subdirectory(btha2dp EXCLUDE_FROM_ALL)
