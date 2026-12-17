# rosmesa.dll, the Mesa WGL ICD: softpipe, r600 through radeonfb's KMS
# subset (rosdrm) and nvc0 through nouveau.sys's (nvdrm). Built from the
# pinned Mesa release by miniport/radeon/mesa/build.sh, which downloads and
# checks the archive and applies radeon's patches, then nouveau's. It needs bash, curl, meson, ninja and the
# x86_64-w64-mingw32 toolchain, so it is off unless asked for.
#
# Display drivers name their ICD themselves: a miniport returns the
# OpenGLDriver value of its device key through IOCTL_FB_QUERY_OPENGL and
# framebuf answers opengl32 with it (displays/framebuf/opengl.h). This file
# only puts the DLL and its OpenGLDrivers\RosMesa key on the image.
option(ROSMESA_BUILD "Build the Mesa OpenGL ICD rosmesa.dll from source (amd64)" OFF)

if(ROSMESA_BUILD)
    if(NOT ARCH STREQUAL "amd64")
        message(FATAL_ERROR "ROSMESA_BUILD requires an amd64 build")
    endif()
    if(FRAMEBUF_MESA_DLL)
        message(FATAL_ERROR "ROSMESA_BUILD builds rosmesa.dll; do not also set FRAMEBUF_MESA_DLL")
    endif()
    foreach(_tool bash curl meson ninja x86_64-w64-mingw32-gcc x86_64-w64-mingw32-g++)
        find_program(_rosmesa_tool ${_tool})
        if(NOT _rosmesa_tool)
            message(FATAL_ERROR "ROSMESA_BUILD needs ${_tool}")
        endif()
        unset(_rosmesa_tool CACHE)
    endforeach()

    set(_rosmesa_src ${CMAKE_CURRENT_SOURCE_DIR}/miniport/radeon/mesa)
    set(_rosmesa_nv ${CMAKE_CURRENT_SOURCE_DIR}/miniport/nouveau)
    set(_rosmesa_work ${CMAKE_CURRENT_BINARY_DIR}/rosmesa-work)
    # Mesa itself is pinned by build.sh; these are the inputs from this tree.
    file(GLOB_RECURSE _rosmesa_inputs CONFIGURE_DEPENDS
         ${_rosmesa_src}/build.sh
         ${_rosmesa_src}/patches/*.patch
         ${_rosmesa_src}/rosdrm/rosdrm.c
         ${_rosmesa_src}/rosdrm/include/*
         ${_rosmesa_nv}/mesa/patches/*.patch
         ${_rosmesa_nv}/mesa/nvdrm/nvdrm.c
         ${_rosmesa_nv}/mesa/nvdrm/include/*)
    list(APPEND _rosmesa_inputs
         ${CMAKE_CURRENT_SOURCE_DIR}/miniport/radeon/drm/rdrm_proto.h
         ${_rosmesa_nv}/drm/ndrm_proto.h
         ${_rosmesa_nv}/mesa/mingw.ini)
    add_custom_command(
        OUTPUT ${_rosmesa_work}/rosmesa.dll
        COMMAND bash ${_rosmesa_src}/build.sh ${_rosmesa_work}
        DEPENDS ${_rosmesa_inputs}
        COMMENT "Building the Mesa ICD rosmesa.dll"
        USES_TERMINAL)
    add_custom_target(rosmesa_icd DEPENDS ${_rosmesa_work}/rosmesa.dll)
    add_cd_file(TARGET rosmesa_icd FILE ${_rosmesa_work}/rosmesa.dll
                DESTINATION reactos/system32 FOR all)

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
