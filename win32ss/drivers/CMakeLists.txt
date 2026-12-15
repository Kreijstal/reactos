
option(ENABLE_NOUVEAU "Include the experimental GF114/GP106 GOP miniport on installation media" OFF)
option(ENABLE_RADEON_MESA "Use the Mesa framebuffer display driver with radeonfb" OFF)
option(ENABLE_UEFIFB_MESA "Use the Mesa framebuffer display driver with UEFI GOP" OFF)
option(ENABLE_CDD_MESA "Offer Mesa on WDDM displays without a native OpenGL ICD" OFF)
set(FRAMEBUF_MESA_DLL "" CACHE FILEPATH "Path to the amd64 Mesa WGL rosmesa.dll")
# Declared before displays/ so mesafb and radeonfb agree on the probe build.
set(RADEON_ARUBA_FIRMWARE_DIR "" CACHE PATH "Directory with ARUBA_{pfp,me}.bin for the experimental X550DP draw test")
if(NOUVEAU_MESA_DLL AND NOT FRAMEBUF_MESA_DLL)
    set(FRAMEBUF_MESA_DLL "${NOUVEAU_MESA_DLL}")
endif()
if((ENABLE_RADEON_MESA OR ENABLE_UEFIFB_MESA OR ENABLE_CDD_MESA) AND NOT FRAMEBUF_MESA_DLL)
    message(FATAL_ERROR "Mesa display drivers require FRAMEBUF_MESA_DLL")
endif()
if(FRAMEBUF_MESA_DLL)
    if(NOT ARCH STREQUAL "amd64" OR NOT EXISTS "${FRAMEBUF_MESA_DLL}")
        message(FATAL_ERROR "FRAMEBUF_MESA_DLL requires an existing DLL and an amd64 build")
    endif()
    configure_file("${FRAMEBUF_MESA_DLL}" rosmesa.dll COPYONLY)
    set(FB_ICD_REG [=[

HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Dll",0x00000000,"rosmesa.dll"
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Version",0x00010001,1
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","DriverVersion",0x00010001,1
HKLM,"SOFTWARE\Microsoft\Windows NT\CurrentVersion\OpenGLDrivers\RosMesa","Flags",0x00010001,0]=])
    if(ENABLE_NOUVEAU OR ENABLE_RADEON_MESA OR ENABLE_UEFIFB_MESA OR ENABLE_CDD_MESA)
        add_cd_file(FILE ${CMAKE_CURRENT_BINARY_DIR}/rosmesa.dll DESTINATION reactos/system32 FOR all)
        # CDD and early GOP startup can run before a PnP INF installs the ICD.
        set(icd_inf "${CMAKE_CURRENT_BINARY_DIR}/rosmesa_reg.inf")
        file(CONFIGURE OUTPUT "${icd_inf}" CONTENT "[AddReg]\n@FB_ICD_REG@\n" @ONLY)
        add_registry_inf("${icd_inf}")
    endif()
endif()

add_subdirectory(displays)
add_subdirectory(font)
add_subdirectory(miniport)
add_subdirectory(videoprt)
add_subdirectory(watchdog)
add_subdirectory(wddm)

