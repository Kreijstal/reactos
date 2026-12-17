# nvkm/ holds MIT-licensed code ported from Linux nouveau (see each file).
add_library(nouveau MODULE EXCLUDE_FROM_ALL nouveau.c channel.c submit.c gpu_selftest.c nvkm/nvkm_all.c
            nouveau_drm.c drm/ndrm.c
            ../uefifb/framebuffer.c nouveau.rc)
set_module_type(nouveau kernelmodedriver)
add_importlibs(nouveau ntoskrnl videoprt)
target_link_libraries(nouveau libcntpr)
if(NOT MSVC)
    target_compile_options(nouveau PRIVATE -Wformat)
endif()

set(NV_DISPLAY framebuf)
set(NV_ICD_FILE "")
set(NV_ICD_REG "")
if(FRAMEBUF_MESA_DLL)
    set(NV_DISPLAY mesafb)
    set(NV_ICD_FILE "\nrosmesa.dll")
    set(NV_ICD_REG "${FB_ICD_REG}")
    add_dependencies(nouveau mesafb)
endif()

configure_file(nouveau.inf.in nouveau.inf.txt @ONLY)
set(nv_inf ${CMAKE_CURRENT_BINARY_DIR}/nouveau.inf)
utf16le_convert(${nv_inf}.txt ${nv_inf})
add_custom_target(nouveau_inf_files DEPENDS ${nv_inf})
add_dependencies(nouveau nouveau_inf_files)

if(ENABLE_NOUVEAU)
    set_property(TARGET nouveau PROPERTY EXCLUDE_FROM_ALL FALSE)
    add_cd_file(TARGET nouveau DESTINATION reactos/system32/drivers FOR all)
    add_cd_file(FILE ${nv_inf} TARGET nouveau_inf_files DESTINATION reactos/inf FOR all)
    # Bind the GF114 at boot, before win32k builds the desktop (bug 1789).
    configure_file(nouveau_reg.inf.in nouveau_reg.inf @ONLY)
    add_registry_inf(${CMAKE_CURRENT_BINARY_DIR}/nouveau_reg.inf)
endif()
