# rosmesa.dll, the Mesa WGL ICD: softpipe, r600 through radeonfb's KMS
# subset (rosdrm), nvc0 through nouveau.sys's (nvdrm) and iris through
# intelfb.sys's (idrm). Built from the pinned Mesa release by
# miniport/radeon/mesa/build.sh, which applies radeon's patches, then
# nouveau's, then intel's. Every amd64 build makes it, as the radeon
# microcode is fetched (miniport/radeon/firmware/firmware.cmake): the archive
# is downloaded here at configure time and checked against build.sh's hash.
# Without the host tools or the network the image ships without it, and
# opengl32 draws in software. The WoW64 guest (ARCH i386, SARCH wow64) makes
# the 32-bit one, for SysWOW64: win32ss includes this file for it, as it
# skips the drivers directory.
#
# Display drivers name their ICD themselves: a miniport returns the
# OpenGLDriver value of its device key through IOCTL_FB_QUERY_OPENGL and
# framebuf answers opengl32 with it (displays/framebuf/opengl.h); cdd names
# RosMesa (displays/rosmesa.h). This file puts the DLL and its
# OpenGLDrivers\RosMesa key on the image.

# Why rosmesa.dll cannot be built here, or empty if it can.
function(rosmesa_missing _out _work _triplet)
    set(${_out} "" PARENT_SCOPE)
    foreach(_tool bash meson ninja patch tar xz sha256sum flex bison python3
                  ${_triplet}-gcc ${_triplet}-g++ ${_triplet}-ar
                  ${_triplet}-strip ${_triplet}-windres)
        find_program(_rosmesa_found ${_tool})
        set(_rosmesa_tool ${_rosmesa_found})
        unset(_rosmesa_found CACHE)
        if(NOT _rosmesa_tool)
            set(${_out} "${_tool} is not installed" PARENT_SCOPE)
            return()
        endif()
        if(_tool STREQUAL "meson")
            execute_process(COMMAND ${_rosmesa_tool} --version OUTPUT_VARIABLE _version
                            OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _result)
            if(NOT _result EQUAL 0 OR _version VERSION_LESS 1.1.0)
                set(${_out} "Mesa needs meson 1.1.0 or newer, not '${_version}'" PARENT_SCOPE)
                return()
            endif()
        elseif(_tool STREQUAL "python3")
            execute_process(COMMAND ${_rosmesa_tool} -c "import mako, yaml"
                            RESULT_VARIABLE _result OUTPUT_QUIET ERROR_QUIET)
            if(NOT _result EQUAL 0)
                set(${_out} "Mesa needs the python3 modules mako and yaml" PARENT_SCOPE)
                return()
            endif()
        elseif(_tool STREQUAL "${_triplet}-g++")
            # A cross compiler without the mingw-w64 runtime fails here, not
            # an hour into the build.
            file(MAKE_DIRECTORY ${_work})
            file(WRITE ${_work}/probe.cpp
                 "#include <mutex>\n#include <windows.h>\nstd::mutex m;\n"
                 "int main() { std::lock_guard<std::mutex> l(m); return GetCurrentProcessId() == 0; }\n")
            execute_process(COMMAND ${_rosmesa_tool} -std=c++17 -static ${_work}/probe.cpp
                                    -o ${_work}/probe.exe
                            RESULT_VARIABLE _result OUTPUT_QUIET ERROR_VARIABLE _error)
            file(REMOVE ${_work}/probe.cpp ${_work}/probe.exe)
            if(NOT _result EQUAL 0)
                set(${_out} "${_triplet}-g++ cannot build a Windows C++17 program" PARENT_SCOPE)
                return()
            endif()
        endif()
    endforeach()
endfunction()

set(_rosmesa_build FALSE)
set(_rosmesa_triplet "")
if(ARCH STREQUAL "amd64")
    set(_rosmesa_triplet x86_64-w64-mingw32)
elseif(ARCH STREQUAL "i386" AND SARCH STREQUAL "wow64")
    set(_rosmesa_triplet i686-w64-mingw32)
endif()
if(_rosmesa_triplet)
    set(_rosmesa_src ${CMAKE_CURRENT_LIST_DIR}/miniport/radeon/mesa)
    set(_rosmesa_work ${CMAKE_CURRENT_BINARY_DIR}/rosmesa-work)
    rosmesa_missing(_rosmesa_why ${_rosmesa_work} ${_rosmesa_triplet})
    if(NOT _rosmesa_why)
        # The archive and its hash are build.sh's.
        file(STRINGS ${_rosmesa_src}/build.sh _version REGEX "^version=")
        file(STRINGS ${_rosmesa_src}/build.sh _hash REGEX "^echo \"[0-9a-f]+  \\$archive\"")
        string(REGEX REPLACE "^version=" "" _version "${_version}")
        string(REGEX REPLACE "^echo \"([0-9a-f]+) .*" "\\1" _hash "${_hash}")
        set(_archive ${_rosmesa_work}/mesa-${_version}.tar.xz)
        if(EXISTS ${_archive})
            file(SHA256 ${_archive} _have)
            if(NOT _have STREQUAL _hash)
                file(REMOVE ${_archive})
            endif()
        endif()
        if(NOT EXISTS ${_archive})
            # EXPECTED_HASH would make a failed download a configure error.
            file(DOWNLOAD https://archive.mesa3d.org/mesa-${_version}.tar.xz ${_archive}.part
                 TIMEOUT 600 STATUS _status)
            list(GET _status 0 _code)
            if(_code EQUAL 0)
                file(SHA256 ${_archive}.part _have)
                if(NOT _have STREQUAL _hash)
                    set(_status "SHA-256 ${_have}, expected ${_hash}")
                endif()
            endif()
            if(_code EQUAL 0 AND _have STREQUAL _hash)
                file(RENAME ${_archive}.part ${_archive})
            else()
                file(REMOVE ${_archive}.part)
                set(_rosmesa_why "mesa-${_version}.tar.xz could not be downloaded (${_status})")
            endif()
        endif()
    endif()
    if(_rosmesa_why)
        message(WARNING "rosmesa.dll is not built: ${_rosmesa_why}. "
                        "The image ships without the Mesa ICD; opengl32 draws in software.")
    else()
        set(_rosmesa_build TRUE)
    endif()
endif()

if(_rosmesa_build)
    set(_rosmesa_nv ${CMAKE_CURRENT_LIST_DIR}/miniport/nouveau)
    set(_rosmesa_intel ${CMAKE_CURRENT_LIST_DIR}/miniport/intel)
    # Mesa itself is pinned by build.sh; these are the inputs from this tree.
    file(GLOB_RECURSE _rosmesa_inputs CONFIGURE_DEPENDS
         ${_rosmesa_src}/build.sh
         ${_rosmesa_src}/patches/*.patch
         ${_rosmesa_src}/rosdrm/rosdrm.c
         ${_rosmesa_src}/rosdrm/include/*
         ${_rosmesa_nv}/mesa/patches/*.patch
         ${_rosmesa_nv}/mesa/nvdrm/nvdrm.c
         ${_rosmesa_nv}/mesa/nvdrm/include/*
         ${_rosmesa_intel}/mesa/patches/*.patch
         ${_rosmesa_intel}/mesa/idrm/idrm.c
         ${_rosmesa_intel}/mesa/idrm/include/*)
    list(APPEND _rosmesa_inputs
         ${CMAKE_CURRENT_LIST_DIR}/miniport/radeon/drm/rdrm_proto.h
         ${_rosmesa_nv}/drm/ndrm_proto.h
         ${_rosmesa_intel}/drm/idrm_proto.h
         ${_rosmesa_nv}/mesa/mingw.ini)
    add_custom_command(
        OUTPUT ${_rosmesa_work}/rosmesa.dll
        COMMAND bash ${_rosmesa_src}/build.sh ${_rosmesa_work} ${_rosmesa_triplet}
        DEPENDS ${_rosmesa_inputs}
        COMMENT "Building the Mesa ICD rosmesa.dll"
        USES_TERMINAL)
    add_custom_target(rosmesa_icd DEPENDS ${_rosmesa_work}/rosmesa.dll)
    add_cd_file(TARGET rosmesa_icd FILE ${_rosmesa_work}/rosmesa.dll
                DESTINATION reactos/system32 FOR all)

    # 32-bit processes read the key in their registry view, which setup
    # copies from this one (syssetup InitializeWow64Registry).
    set(_rosmesa_reg ${CMAKE_CURRENT_BINARY_DIR}/rosmesa_icd_reg.inf)
    file(WRITE ${_rosmesa_reg} [=[
[AddReg]
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Dll",0x00000000,"rosmesa.dll"
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Version",0x00010001,1
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","DriverVersion",0x00010001,1
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Flags",0x00010001,0
]=])
    add_registry_inf(${_rosmesa_reg})
endif()
