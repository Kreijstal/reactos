# Aruba (Trinity/Richland) microcode from linux-firmware: CP (PFP, ME) for the
# GFX ring and RLC for GFX clock and power gating. The binaries are not kept in
# the tree: they are downloaded once at configure time, pinned by SHA-256, and
# put on the boot media with AMD's license. Without them (offline build,
# download refused) the driver runs with the GFX ring or the gating off; each
# file that did arrive still goes on the media.

set(RADEON_FIRMWARE_URL "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/radeon"
    CACHE STRING "Where to download the radeon microcode from")
set(_radeon_fw_dir ${CMAKE_CURRENT_BINARY_DIR}/firmware)

set(_radeon_fw_files
    "ARUBA_pfp.bin=70f9a3bf69f39215795d7d868b2f28a3e6dd140515fb7ac3a132a9b730c6b443=the Aruba GFX ring stays off"
    "ARUBA_me.bin=d1b2ce040adf9b2229abd53cb9439dfe3b8e30b7ffe7fba6b2f90803b9e859c3=the Aruba GFX ring stays off"
    "ARUBA_rlc.bin=a759f856e80c04d4fe6289f1f184ef3a7fcc6ac319eeff220f2c1cc4a8c376ef=Aruba GFX clock and power gating stay off")

set(_radeon_fw_any FALSE)
foreach(_entry ${_radeon_fw_files})
    string(REPLACE "=" ";" _pair "${_entry}")
    list(GET _pair 0 _name)
    list(GET _pair 1 _hash)
    list(GET _pair 2 _without)
    set(_file ${_radeon_fw_dir}/${_name})
    if(EXISTS ${_file})
        file(SHA256 ${_file} _have)
        if(NOT _have STREQUAL _hash)
            file(REMOVE ${_file})
        endif()
    endif()
    if(NOT EXISTS ${_file})
        # EXPECTED_HASH would make a failed download a configure error.
        file(DOWNLOAD ${RADEON_FIRMWARE_URL}/${_name} ${_file}.part
             TIMEOUT 60 STATUS _status)
        list(GET _status 0 _code)
        if(_code EQUAL 0)
            file(SHA256 ${_file}.part _have)
            if(NOT _have STREQUAL _hash)
                set(_code 1)
                set(_status "SHA-256 ${_have}, expected ${_hash}")
            endif()
        endif()
        if(_code EQUAL 0)
            file(RENAME ${_file}.part ${_file})
        else()
            file(REMOVE ${_file}.part)
            message(WARNING "radeonfb: could not download ${_name} (${_status}); ${_without}")
        endif()
    endif()
    if(EXISTS ${_file})
        add_cd_file(FILE ${_file} DESTINATION reactos/system32/drivers/firmware/radeon FOR all)
        set(_radeon_fw_any TRUE)
    endif()
endforeach()

if(_radeon_fw_any)
    add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/LICENSE.radeon DESTINATION reactos/system32/drivers/firmware/radeon FOR all)
endif()
