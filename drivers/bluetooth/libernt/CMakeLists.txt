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

bt_driver(bthusb kmdfdriver bthusb.c intel.c usb.c)
set(firmware "${sdk}/lib/drivers/rtkbtfw")
target_sources(bthusb PRIVATE "${firmware}/rtkbtfw.c")
target_include_directories(bthusb PRIVATE "${firmware}")
add_importlibs(bthusb ntoskrnl hal usbd)

bt_driver(bthmini kmdfdriver bthmini.c brb.c comport.c conn.c enum.c gatt.c le.c
    hci.c l2cap.c radio.c rfcomm.c sdp.c sdpclient.c smp.c tdi.c)
set(rsna "${sdk}/lib/drivers/rsna_supplicant")
target_sources(bthmini PRIVATE sddl.c "${rsna}/rsna_p256.c"
    "${rsna}/rsna_aes.c" "${rsna}/rsna_cmac.c")
target_include_directories(bthmini PRIVATE "${rsna}")
add_importlibs(bthmini ntoskrnl hal cng)

foreach(inf "${bt}/btha2dp/btha2dp.inf" "${CMAKE_CURRENT_SOURCE_DIR}/bth.inf")
    get_filename_component(name "${inf}" NAME)
    utf16le_convert("${inf}" "${CMAKE_CURRENT_BINARY_DIR}/${name}")
    list(APPEND bt_infs "${CMAKE_CURRENT_BINARY_DIR}/${name}")
endforeach()
add_custom_target(bluetooth_infs DEPENDS ${bt_infs})
add_cd_file(FILE ${bt_infs} TARGET bluetooth_infs DESTINATION reactos/inf FOR all)
