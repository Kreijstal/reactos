# Optional, separately built GPL-3.0-or-later drivers. Keep LiberNT sources
# external and compile only the requested modules against this fork's headers.
set(LIBERNT_FS_SOURCE_DIR "" CACHE PATH "Path to a local LiberNT checkout")
set(fs_dir "${LIBERNT_FS_SOURCE_DIR}/drivers/filesystems")
set(lib_dir "${LIBERNT_FS_SOURCE_DIR}/sdk/lib/3rdparty")
if(NOT IS_DIRECTORY "${fs_dir}")
    message(FATAL_ERROR "Set LIBERNT_FS_SOURCE_DIR to the root of a LiberNT checkout")
endif()

# Expose the newer information classes locally, without changing the NT
# version selected for kernel exports or the rest of the system.
remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT})
add_definitions(-D_WIN32_WINNT=0xA00 -DNTDDI_VERSION=0x0A000000)

function(add_libernt_fs name)
    set(sources ${ARGN})
    list(TRANSFORM sources PREPEND "${fs_dir}/${name}/")
    configure_file(driver.rc.in ${name}.rc @ONLY)
    add_library(${name} MODULE ${sources} "${CMAKE_CURRENT_BINARY_DIR}/${name}.rc")
    set_module_type(${name} kernelmodedriver)
    target_link_libraries(${name} ${PSEH_LIB} memcmp)
    add_cd_file(TARGET ${name} DESTINATION reactos/system32/drivers FOR all)
    configure_file(driver.inf.in ${name}_reg.inf @ONLY)
    add_registry_inf("${CMAKE_CURRENT_BINARY_DIR}/${name}_reg.inf")
endfunction()

if(LIBERNT_EXFAT)
    set(fatfs "${lib_dir}/fatfs")
    add_library(exfat_fatfs STATIC "${fatfs}/ff.c" "${fatfs}/ffunicode.c")
    target_include_directories(exfat_fatfs PUBLIC "${fatfs}")
    target_compile_definitions(exfat_fatfs PUBLIC FF_USE_REACTOS_TYPES FF_LFN_UNICODE=1 UNICODE _UNICODE)
    add_dependencies(exfat_fatfs xdk)
    add_libernt_fs(exfat create.c dirctl.c driver.c fsctl.c info.c misc.c rw.c)
    target_link_libraries(exfat exfat_fatfs)
    add_importlibs(exfat ntoskrnl hal)
endif()

if(LIBERNT_EXT4)
    add_subdirectory("${lib_dir}/lwext4" lwext4)
    add_libernt_fs(ext4 core/e4core.c core/e4resize.c core/e4stage.c
        close.c create.c device.c dirctrl.c driver.c ea.c fastio.c fcb.c
        fileinfo.c fsctl.c misc.c read.c volinfo.c volume.c write.c)
    if(MSVC)
        set(compat_options "/FIext4_compat.h")
    else()
        set(compat_options "-include;ext4_compat.h")
    endif()
    foreach(unit fcb dirctrl fileinfo fsctl)
        set_property(SOURCE "${fs_dir}/ext4/${unit}.c" APPEND PROPERTY COMPILE_OPTIONS "${compat_options}")
    endforeach()
    target_link_libraries(ext4 lwext4)
    if(DLL_EXPORT_VERSION LESS 0x601)
        target_compile_definitions(ext4 PRIVATE EXT4_LOCAL_UTF8)
        target_link_libraries(ext4 ntoskrnl_vista)
    endif()
    # Resolve both static UTF-8 functions before consulting kernel imports.
    add_importlibs(ext4 ntoskrnl hal)
endif()
