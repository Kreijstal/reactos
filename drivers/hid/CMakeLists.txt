add_subdirectory(hidclass)
add_subdirectory(hidparse)
add_subdirectory(hidusb)
add_subdirectory(kbdhid)
add_subdirectory(mouhid)

# Protocol codec only. No transport driver or device binding.
add_subdirectory(hidi2c EXCLUDE_FROM_ALL)
