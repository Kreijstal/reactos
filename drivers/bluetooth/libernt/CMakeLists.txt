set(bt "${REACTOS_SOURCE_DIR}/drivers/bluetooth")
set(sdk "${REACTOS_SOURCE_DIR}/sdk")
# Keep the newer Bluetooth declarations private to this optional stack.
include_directories(BEFORE "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/libernt" "${bt}/include")

remove_definitions(-D_WIN32_WINNT=${REACTOS_TARGET_NT})


function(bt_driver name kind)
    set(sources ${ARGN})
    list(TRANSFORM sources PREPEND "${bt}/${name}/")
    configure_file(driver.rc.in ${name}.rc @ONLY)
    add_library(${name} MODULE ${sources} "${CMAKE_CURRENT_BINARY_DIR}/${name}.rc")
    set_module_type(${name} ${kind})
    target_link_libraries(${name} libcntpr ${PSEH_LIB})
    add_cd_file(TARGET ${name} DESTINATION reactos/system32/drivers NO_CAB FOR all)
endfunction()

bt_driver(btha2dp kernelmodedriver a2dp.c adapter.cpp miniport.cpp guid.cpp purecall.cpp)
# KMDF supplies the header version for both transport drivers.
target_compile_definitions(btha2dp PRIVATE _WIN32_WINNT=0x603 NTDDI_VERSION=0x06030000)
if(MSVC)
    set(portcls_options "/FIportcls_compat.h")
else()
    set(portcls_options "-include;portcls_compat.h")
endif()
foreach(unit adapter miniport)
    set_property(SOURCE "${bt}/btha2dp/${unit}.cpp" APPEND PROPERTY COMPILE_OPTIONS "${portcls_options}")
endforeach()
target_link_libraries(btha2dp btha2dp_sbc)
add_importlibs(btha2dp portcls ntoskrnl hal)

bt_driver(bthusb kmdfdriver ar3012.c bthusb.c intel.c usb.c)
set(firmware "${sdk}/lib/drivers/rtkbtfw")
target_sources(bthusb PRIVATE "${firmware}/rtkbtfw.c")
target_include_directories(bthusb PRIVATE "${firmware}")
add_importlibs(bthusb ntoskrnl hal usbd)

set(AR3012_FIRMWARE_DIR "" CACHE PATH "Local ar3k directory containing uncompressed AR3012 DFU files")
if(AR3012_FIRMWARE_DIR)
    file(GLOB ar3012_images LIST_DIRECTORIES false CONFIGURE_DEPENDS
        "${AR3012_FIRMWARE_DIR}/AthrBT_0x????????.dfu"
        "${AR3012_FIRMWARE_DIR}/ramps_0x????????_??.dfu")
    if(NOT ar3012_images)
        message(FATAL_ERROR "No AR3012 DFU files in ${AR3012_FIRMWARE_DIR}")
    endif()
    add_cd_file(FILE ${ar3012_images} DESTINATION reactos/system32/drivers/ar3k FOR all)
endif()

bt_driver(bthmini kmdfdriver bthmini.c brb.c comport.c conn.c enum.c gatt.c le.c
    hci.c l2cap.c radio.c rfcomm.c sdp.c sdpclient.c smp.c tdi.c vdp.c)
set(rsna "${sdk}/lib/drivers/rsna_supplicant")
target_sources(bthmini PRIVATE sddl.c "${rsna}/rsna_p256.c"
    "${rsna}/rsna_aes.c" "${rsna}/rsna_cmac.c")
target_include_directories(bthmini PRIVATE "${rsna}")
add_importlibs(bthmini ntoskrnl hal cng)

bt_driver(bthpan kernelmodedriver bthpan.c)
target_compile_definitions(bthpan PRIVATE NDIS50_MINIPORT NDIS_MINIPORT_DRIVER NDIS_LEGACY_MINIPORT=1
    _WIN32_WINNT=0x603 NTDDI_VERSION=0x06030000)
add_importlibs(bthpan ndis ntoskrnl hal)

set(profile_infs "${bt}/btha2dp/btha2dp.inf" "${bt}/bthpan/bthpan.inf" "${CMAKE_CURRENT_SOURCE_DIR}/bth.inf")
foreach(profile hidbth hidbthle hidavrcp)
    bt_driver(${profile} kernelmodedriver ${profile}.c)
    target_compile_definitions(${profile} PRIVATE _WIN32_WINNT=0x603 NTDDI_VERSION=0x06030000)
    add_importlibs(${profile} hidclass ntoskrnl hal)
    list(APPEND profile_infs "${bt}/${profile}/${profile}.inf")
endforeach()

foreach(inf IN LISTS profile_infs)
    get_filename_component(name "${inf}" NAME)
    utf16le_convert("${inf}" "${CMAKE_CURRENT_BINARY_DIR}/${name}")
    list(APPEND bt_infs "${CMAKE_CURRENT_BINARY_DIR}/${name}")
endforeach()
add_custom_target(bluetooth_infs DEPENDS ${bt_infs})
add_cd_file(FILE ${bt_infs} TARGET bluetooth_infs DESTINATION reactos/inf FOR all)
