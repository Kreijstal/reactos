# SPDX-License-Identifier: GPL-2.0-or-later
# The legacy linux-firmware images contain big endian dwords with no header.
# Pin both images before converting them to native register values.
function(aruba_microcode engine checksum)
    set(path "${RADEON_ARUBA_FIRMWARE_DIR}/ARUBA_${engine}.bin")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(SHA256 "${path}" digest)
    if(NOT digest STREQUAL checksum)
        message(FATAL_ERROR "Unexpected SHA256 for ${path}")
    endif()
    file(READ "${path}" hex HEX)
    string(REGEX REPLACE "(........)" "0x\\1u,\n" words "${hex}")
    file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/aruba_${engine}.inc"
         CONTENT "@words@" @ONLY)
endfunction()

aruba_microcode(pfp 70f9a3bf69f39215795d7d868b2f28a3e6dd140515fb7ac3a132a9b730c6b443)
aruba_microcode(me d1b2ce040adf9b2229abd53cb9439dfe3b8e30b7ffe7fba6b2f90803b9e859c3)
