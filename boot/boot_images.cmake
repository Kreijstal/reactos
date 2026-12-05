
# Include ARM64 hardware boot media configuration.
include(${CMAKE_SOURCE_DIR}/media/boot/arm64_boot_media.cmake)

# EFI platform ID - Used for naming the EFI boot image on supported platforms.
if(ARCH STREQUAL "i386")
    if(NOT (SARCH STREQUAL "pc98" OR SARCH STREQUAL "xbox"))
        set(EFI_PLATFORM_ID "ia32")
    endif()
elseif(ARCH STREQUAL "amd64")
    set(EFI_PLATFORM_ID "x64")
elseif(ARCH STREQUAL "ia64")
    set(EFI_PLATFORM_ID "ia64")
elseif(ARCH STREQUAL "arm")
    set(EFI_PLATFORM_ID "arm")
elseif(ARCH STREQUAL "arm64")
    set(EFI_PLATFORM_ID "aa64")
else()
    message(FATAL_ERROR "Unknown ARCH '" ${ARCH} "', cannot generate a valid UEFI boot image filename.")
endif()

## efisys.bin
if(DEFINED EFI_PLATFORM_ID)
    set(EFI_SYSTEM_IMAGE_SECTORS 8192)

    if(FREELDR_HAS_BIOS_BOOT)
        set(_efisys_boot_options -boot ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/fat.bin)
        set(_efisys_boot_depends fat)
    else()
        unset(_efisys_boot_options)
        unset(_efisys_boot_depends)
    endif()

    add_custom_target(efisys
        COMMAND native-fatten ${CMAKE_CURRENT_BINARY_DIR}/efisys.bin -format ${EFI_SYSTEM_IMAGE_SECTORS} EFIBOOT
            ${_efisys_boot_options}
            -mkdir EFI -mkdir EFI/BOOT -add $<TARGET_FILE:uefildr> EFI/BOOT/boot${EFI_PLATFORM_ID}.efi
        DEPENDS native-fatten ${_efisys_boot_depends} uefildr
        VERBATIM)
endif()


# Create an 'empty' directory (guaranteed to be empty) to be able to add
# arbitrary empty directories to the ISO image using mkisofs.
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/empty)

# Retrieve the full paths to the generated boot files.
if(FREELDR_HAS_BIOS_BOOT)
    set(_isombr_file  ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/isombr.bin)  # get_target_property(_isombr_file  isombr  LOCATION)
    set(_isoboot_file ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/isoboot.bin) # get_target_property(_isoboot_file isoboot LOCATION)
    set(_isobtrt_file ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/isobtrt.bin) # get_target_property(_isobtrt_file isobtrt LOCATION)
endif()
if(DEFINED EFI_PLATFORM_ID)
    set(_efisys_file  ${CMAKE_CURRENT_BINARY_DIR}/efisys.bin) # get_target_property(_efisys_file  efisys  LOCATION)
endif()

# Create an mkisofs sort file that defines an explicit ordering to place the
# boot files at the beginning of the ISO image, making its analysis easier.
# See mkisofs/schilytools/mkisofs/README.sort for more details.
#
# As the default file sort weight is '0', give the boot files sort weights >= 1.
# Note that, sadly, '-sort' does not work using grafted points. As a result, we
# need in particular to use the boot catalog file "path" that mkisofs expects.
# Indeed, the boot catalog file name is appended to the first host-system path
# listed in the file list (whatever it is), and this does not work well if the
# first item is a graft point, especially if it's a file and not a directory.
#
# To fix that, the trick is to use, as the first file item, the empty directory
# created earlier. This ensures that:
# - the boot catalog file path is meaningful;
# - since its contents are included by mkisofs at the root of the ISO image,
#   using the empty directory ensures that no extra unwanted files are added.
#
set(ISO_SORT_FILE_DATA "${CMAKE_CURRENT_BINARY_DIR}/empty/boot.catalog 4\n")
if(FREELDR_HAS_BIOS_BOOT)
    string(APPEND ISO_SORT_FILE_DATA "${_isoboot_file} 3\n${_isobtrt_file} 2\n")
endif()
if(DEFINED EFI_PLATFORM_ID)
    string(APPEND ISO_SORT_FILE_DATA "${_efisys_file} 1\n")
endif()
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bootfiles.sort ${ISO_SORT_FILE_DATA})

# ISO image identifier names
set(ISO_MANUFACTURER "ReactOS Project") # For both the publisher and the preparer
set(ISO_VOLNAME      "ReactOS")         # For both the Volume ID and the Volume set ID

# ISO image options
set(ISO_COMMON_OPTIONS
    -iso-level 4 -publisher ${ISO_MANUFACTURER} -preparer ${ISO_MANUFACTURER} -volid ${ISO_VOLNAME} -volset ${ISO_VOLNAME})
set(ISO_LAYOUT_OPTIONS
    -duplicates-once -no-cache-inodes -graft-points)
# Boot catalog and sorting files options
set(ISO_BOOT_FILES_OPTIONS
    -hide boot.catalog -sort ${CMAKE_CURRENT_BINARY_DIR}/bootfiles.sort)

## "El Torito" ISO boot options
# ISO_BOOT_OPTIONS; ISO_BOOT_OPTIONS_REGTEST (only for BootCDRegTest)

# BIOS-based PC boot entry and hybrid MBR (x86/x64 only)
if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    set(ISO_BOOT_OPTIONS
        -eltorito-platform x86 -eltorito-boot loader/isoboot.bin -no-emul-boot -boot-load-size 4)
    set(ISO_BOOT_OPTIONS_REGTEST
        -eltorito-platform x86 -eltorito-boot loader/isobtrt.bin -no-emul-boot -boot-load-size 4)
    set(ISOHYBRID_BOOTCD_COMMAND
        COMMAND native-isohybrid -b ${_isombr_file} -t 0x96 ${REACTOS_BINARY_DIR}/bootcd.iso)
    set(ISOHYBRID_BOOTCDNTFS_COMMAND
        COMMAND native-isohybrid -b ${_isombr_file} -t 0x96 ${REACTOS_BINARY_DIR}/bootcdntfs.iso)
    set(ISOHYBRID_BOOTCDREGTEST_COMMAND
        COMMAND native-isohybrid -b ${_isombr_file} -t 0x96 ${REACTOS_BINARY_DIR}/bootcdregtest.iso)
    set(ISOHYBRID_KMTESTCD_COMMAND
        COMMAND native-isohybrid -b ${_isombr_file} -t 0x96 ${REACTOS_BINARY_DIR}/kmtestcd.iso)
    set(ISOHYBRID_DEPENDS isombr native-isohybrid)
endif()

# EFI boot entry
if(DEFINED EFI_PLATFORM_ID)
    set(ISO_BOOT_EFI_OPTIONS
        -eltorito-platform efi -eltorito-boot loader/efisys.bin -no-emul-boot)

    if(DEFINED ISO_BOOT_OPTIONS)
        list(APPEND ISO_BOOT_OPTIONS -eltorito-alt-boot)
        list(APPEND ISO_BOOT_OPTIONS_REGTEST -eltorito-alt-boot)
    endif()
    list(APPEND ISO_BOOT_OPTIONS ${ISO_BOOT_EFI_OPTIONS})
    list(APPEND ISO_BOOT_OPTIONS_REGTEST ${ISO_BOOT_EFI_OPTIONS})
endif()


# Create user profile directories in the LiveImage
function(add_allusers_profile_dirs _image_filelist _rootdir)
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Music=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Pictures=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Videos=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Favorites=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Documents=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/Public/Templates=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
endfunction()
function(add_user_profile_dirs _image_filelist _rootdir _username)
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Internet Explorer/Quick Launch=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/Network Shortcuts=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/Printer Shortcuts=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Local/Microsoft/Windows/INetCookies=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Local/Microsoft/Windows/INetCache=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Desktop=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Favorites=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Local/Microsoft/Windows/History=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Music=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Pictures=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Videos=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/Start Menu/Programs=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/Start Menu/Programs/Startup=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/SendTo=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/AppData/Roaming/Microsoft/Windows/Recent=${CMAKE_CURRENT_BINARY_DIR}/empty\n")

    file(APPEND ${_image_filelist} "${_rootdir}/${_username}/Templates=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
endfunction()


## BootCD
# Create the file list
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bootcd.cmake.lst "${CMAKE_CURRENT_BINARY_DIR}/empty\n")

add_custom_target(bootcd
    COMMAND native-mkisofs -quiet -o ${REACTOS_BINARY_DIR}/bootcd.iso
        ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
        -path-list ${CMAKE_CURRENT_BINARY_DIR}/bootcd.$<CONFIG>.lst
    ${ISOHYBRID_BOOTCD_COMMAND}
    DEPENDS ${ISOHYBRID_DEPENDS} native-mkisofs
    VERBATIM)

## BootCDNtfs
# Bootable unattended NTFS update image based on the regular setup payload.
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bootcdntfs.cmake.lst "${CMAKE_CURRENT_BINARY_DIR}/empty\n")

add_custom_target(bootcdntfs
    COMMAND native-mkisofs -quiet -o ${REACTOS_BINARY_DIR}/bootcdntfs.iso
        ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
        -path-list ${CMAKE_CURRENT_BINARY_DIR}/bootcdntfs.$<CONFIG>.lst
    ${ISOHYBRID_BOOTCDNTFS_COMMAND}
    DEPENDS ${ISOHYBRID_DEPENDS} native-mkisofs bootcd
    VERBATIM)

## BootCDRegTest
# Create the file list
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/bootcdregtest.cmake.lst "${CMAKE_CURRENT_BINARY_DIR}/empty\n")

add_custom_target(bootcdregtest
    COMMAND native-mkisofs -quiet -o ${REACTOS_BINARY_DIR}/bootcdregtest.iso
        ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS_REGTEST} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
        -path-list ${CMAKE_CURRENT_BINARY_DIR}/bootcdregtest.$<CONFIG>.lst
    ${ISOHYBRID_BOOTCDREGTEST_COMMAND}
    DEPENDS ${ISOHYBRID_DEPENDS} native-mkisofs
    VERBATIM)

## LiveImage -- the LiveCD file set.  No ISO is produced from it: liveimg.iso
## was built with no El Torito entry at all, so it was never bootable, and its
## only consumer (the RAMDISK graft into the BootCD) is disabled.  The file set
## itself is still very much live -- create_iso_lists() appends it to both the
## BootCD and kmtestcd lists -- and the 'livecd' target remains as the
## dependency aggregator those images and add_cd_file() hang their deps on.
# Create the file list
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "${CMAKE_CURRENT_BINARY_DIR}/empty\n")
# Create TEMP directory
file(APPEND ${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "reactos/TEMP=${CMAKE_CURRENT_BINARY_DIR}/empty\n")

# Create user profile directories
file(APPEND ${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "ProgramData/Microsoft/Windows/Start Menu/Programs/Startup=${CMAKE_CURRENT_BINARY_DIR}/empty\n")
add_allusers_profile_dirs(${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "Users")
add_user_profile_dirs(${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "Users" "Default")
# The LiveCD logs on as LocalSystem; retain its profile directories.
# Match the lowercase config graft for FreeLdr's case-sensitive ISO lookup.
add_user_profile_dirs(${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst "reactos/system32/config" "SystemProfile")

# LiveCD plugins (see dll/win32/syssetup/plugins.md): folders outside the
# source tree, staged under \Plugins\<name>\ of the live file set (so of the
# BootCD too) and installed by syssetup when the LiveCD starts. An entry is
# a plugin folder (it holds an INF) or a folder of plugin folders.
set(ROS_PLUGIN_DIRS "" CACHE STRING "Plugin folders for the LiveCD, a ;-separated list")
set(_plugin_names "")
foreach(_plugin_root IN LISTS ROS_PLUGIN_DIRS)
    get_filename_component(_plugin_root "${_plugin_root}" ABSOLUTE)
    if(NOT IS_DIRECTORY "${_plugin_root}")
        message(FATAL_ERROR "ROS_PLUGIN_DIRS: ${_plugin_root} is not a folder")
    endif()
    file(GLOB _plugin_infs "${_plugin_root}/*.[Ii][Nn][Ff]")
    if(_plugin_infs)
        set(_plugin_folders "${_plugin_root}")
    else()
        file(GLOB _plugin_folders LIST_DIRECTORIES TRUE "${_plugin_root}/*")
    endif()
    foreach(_plugin_folder IN LISTS _plugin_folders)
        file(GLOB _plugin_infs "${_plugin_folder}/*.[Ii][Nn][Ff]")
        if(NOT IS_DIRECTORY "${_plugin_folder}" OR NOT _plugin_infs)
            continue()
        endif()
        get_filename_component(_plugin_name "${_plugin_folder}" NAME)
        string(TOLOWER "${_plugin_name}" _plugin_key)
        if(_plugin_key IN_LIST _plugin_names)
            message(FATAL_ERROR "ROS_PLUGIN_DIRS: two plugins are named ${_plugin_name}")
        endif()
        list(APPEND _plugin_names "${_plugin_key}")
        file(GLOB_RECURSE _plugin_files LIST_DIRECTORIES FALSE CONFIGURE_DEPENDS
             RELATIVE "${_plugin_folder}" "${_plugin_folder}/*")
        foreach(_plugin_file IN LISTS _plugin_files)
            file(APPEND ${CMAKE_CURRENT_BINARY_DIR}/livecd.cmake.lst
                 "Plugins/${_plugin_name}/${_plugin_file}=${_plugin_folder}/${_plugin_file}\n")
        endforeach()
        message(STATUS "LiveCD plugin: ${_plugin_name} (${_plugin_folder})")
    endforeach()
endforeach()
if(ROS_PLUGIN_DIRS AND NOT _plugin_names)
    message(FATAL_ERROR "ROS_PLUGIN_DIRS holds no plugin: a plugin is a folder with an INF file")
endif()

add_custom_target(livecd)

## KmtestCD -- Headless kernel-test bootable. Boots into kmtestrunner.exe via
## BootExecute, runs kmtest drivers, writes results to COM1, and terminates
## QEMU via the isa-debug-exit port. ISO content is the livecd file set with
## hive + freeldr.ini overrides (see add_cd_file's kmtestcd arm and
## create_registry_hives's kmtestcd_hives target).
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/kmtestcd.cmake.lst "${CMAKE_CURRENT_BINARY_DIR}/empty\n")
add_custom_target(kmtestcd
    COMMAND native-mkisofs -quiet -o ${REACTOS_BINARY_DIR}/kmtestcd.iso
        ${ISO_COMMON_OPTIONS} ${ISO_BOOT_OPTIONS} ${ISO_BOOT_FILES_OPTIONS} ${ISO_LAYOUT_OPTIONS}
        -path-list ${CMAKE_CURRENT_BINARY_DIR}/kmtestcd.$<CONFIG>.lst
    ${ISOHYBRID_KMTESTCD_COMMAND}
    DEPENDS ${ISOHYBRID_DEPENDS} native-mkisofs bootcd
    VERBATIM)

# FreeLoader loads its second stage (rosload.exe, BIOS builds only) from its
# own directory, so the FAT disk images carry it next to freeldr.sys
if(FREELDR_HAS_BIOS_BOOT)
    set(_fat_image_rosload -D ROSLOAD_EXE=$<TARGET_FILE:rosload>)
    set(_fat_image_rosload_target rosload)
else()
    set(_fat_image_rosload)
    set(_fat_image_rosload_target)
endif()

## KmtestIMG -- writable FAT disk image variant of KmtestCD.
set(KMTEST_IMAGE_SIZE_MB 1536 CACHE STRING "Kmtest disk image size in MB")
math(EXPR _kmtestimg_partition_sectors "${KMTEST_IMAGE_SIZE_MB} * 2048")
set(_kmtestimg_partition_file ${CMAKE_CURRENT_BINARY_DIR}/kmtest.partition.fat32)
set(_kmtestimg_image_file ${REACTOS_BINARY_DIR}/kmtest.img)
set(_dosmbr_file ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/dosmbr.bin)
set(_fat32_file ${CMAKE_CURRENT_BINARY_DIR}/freeldr/bootsect/fat32.bin)
set(_freeldr_file ${CMAKE_CURRENT_BINARY_DIR}/freeldr/freeldr/freeldr.sys)
set(_kmtestimg_ini ${CMAKE_SOURCE_DIR}/boot/bootdata/kmtestcd/kmtestimg.ini)

add_custom_target(kmtestimg_partition
    COMMAND ${CMAKE_COMMAND}
        -D FATTEN=$<TARGET_FILE:native-fatten>
        -D IMAGE=${_kmtestimg_partition_file}
        -D SECTORS=${_kmtestimg_partition_sectors}
        -D BOOTSECTOR=${_fat32_file}
        -D FILELIST=${CMAKE_CURRENT_BINARY_DIR}/kmtestcd.$<CONFIG>.lst
        -D FREELDR_SYS=${_freeldr_file}
        ${_fat_image_rosload}
        -D FREELDR_INI=${_kmtestimg_ini}
        -D "EXTRADIRS=Documents and Settings"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/create_fat_image.cmake
    DEPENDS native-fatten fat32 freeldr ${_fat_image_rosload_target} kmtestcd
    VERBATIM)

add_custom_target(kmtestimg
    COMMAND native-mkdiskimg
        -o ${_kmtestimg_image_file}
        -mbr ${_dosmbr_file}
        -partition ${_kmtestimg_partition_file}
        -start 2048
        -type 0c
    DEPENDS native-mkdiskimg dosmbr kmtestimg_partition
    VERBATIM)


## LiveIMG -- writable FAT disk image of the live file set: the installed
## system with its hives made by mkhive at build time, so there is no second
## stage of setup to run.  This is how an image configuration without the
## Windows GUI (nano) is installed: boot it, or copy it to a disk.
set(LIVE_IMAGE_SIZE_MB 2048 CACHE STRING "Live disk image size in MB")
math(EXPR _liveimg_partition_sectors "${LIVE_IMAGE_SIZE_MB} * 2048")
set(_liveimg_partition_file ${CMAKE_CURRENT_BINARY_DIR}/live.partition.fat32)
set(_liveimg_ini ${CMAKE_SOURCE_DIR}/boot/bootdata/liveimg.ini)

add_custom_target(liveimg_partition
    COMMAND ${CMAKE_COMMAND}
        -D FATTEN=$<TARGET_FILE:native-fatten>
        -D IMAGE=${_liveimg_partition_file}
        -D SECTORS=${_liveimg_partition_sectors}
        -D BOOTSECTOR=${_fat32_file}
        -D FILELIST=${CMAKE_CURRENT_BINARY_DIR}/livecd.$<CONFIG>.lst
        -D FREELDR_SYS=${_freeldr_file}
        ${_fat_image_rosload}
        -D FREELDR_INI=${_liveimg_ini}
        -D "EXTRADIRS=Documents and Settings"
        -P ${CMAKE_CURRENT_SOURCE_DIR}/create_fat_image.cmake
    DEPENDS native-fatten fat32 freeldr ${_fat_image_rosload_target} livecd
    VERBATIM)

add_custom_target(liveimg
    COMMAND native-mkdiskimg
        -o ${REACTOS_BINARY_DIR}/liveimg.img
        -mbr ${_dosmbr_file}
        -partition ${_liveimg_partition_file}
        -start 2048
        -type 0c
    DEPENDS native-mkdiskimg dosmbr liveimg_partition
    VERBATIM)

if(DEFINED EFI_PLATFORM_ID)
    # For devices such as USB drives, add also the EFI boot image into efi/boot.
    add_cd_file(TARGET efisys FILE ${CMAKE_CURRENT_BINARY_DIR}/efisys.bin DESTINATION loader NO_CAB FOR bootcd regtest)
    add_cd_file(TARGET uefildr DESTINATION efi/boot NO_CAB NAME_ON_CD boot${EFI_PLATFORM_ID}.efi FOR bootcd regtest)
endif()
