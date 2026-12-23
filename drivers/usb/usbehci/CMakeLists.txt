
list(APPEND SOURCE
    debug.c
    roothub.c
    usbehci.c
    usbehci.h)

if(ARCH STREQUAL "i386" OR ARCH STREQUAL "amd64")
    list(APPEND SOURCE amd.c)
    add_asm_files(usbehci_asm amdcfg.S)
endif()

add_library(usbehci MODULE
    ${SOURCE}
    ${usbehci_asm}
    guid.c
    usbehci.rc)

target_compile_definitions(usbehci
    # HACK: Disabled until USB Stack is reinvestigated.
    PRIVATE NO_KERNEL_LIST_ENTRY_CHECKS)

set_module_type(usbehci kernelmodedriver)
add_importlibs(usbehci usbport usbd hal ntoskrnl)
add_pch(usbehci usbehci.h SOURCE)
add_cd_file(TARGET usbehci DESTINATION reactos/system32/drivers NO_CAB FOR all)
