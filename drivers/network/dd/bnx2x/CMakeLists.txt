#
# bnx2x - Broadcom NetXtreme II 10 Gigabit Ethernet (BCM57800, BCM57810,
# BCM57811, BCM57840: the E3 chips), NDIS 6.20.
#
# linux/ holds Linux bnx2x's register, firmware-interface and init-table
# headers and its PHY code (bnx2x_link.c), unmodified. hw_init.c and hw_sp.c
# are the parts of Linux bnx2x_main.c, bnx2x_cmn.c and bnx2x_sp.c that one
# function with one queue needs, behind bnx2x.h. main.c, data.c and oid.c are
# the miniport.
#
# tool/vfio is a model of the chip, served to QEMU over vfio-user, that the
# driver was tested against (tool/vfio/README.md).
#

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNTDDI_VERSION=0x06010000)

list(APPEND BNX2X_LINUX_SOURCE
    linux/bnx2x_link.c)

list(APPEND SOURCE
    data.c
    hw_init.c
    hw_sp.c
    main.c
    oid.c
    bnx2x.h
    hw_internal.h
    nic.h
    offload.h)

add_library(bnx2x MODULE ${SOURCE} ${BNX2X_LINUX_SOURCE} bnx2x.rc)
set_module_type(bnx2x kernelmodedriver)

if(NOT MSVC)
    # The vendored Linux code, compiled the way Linux compiles it
    set_source_files_properties(${BNX2X_LINUX_SOURCE} PROPERTIES COMPILE_OPTIONS
        "-funsigned-char;-Wno-pointer-sign;-Wno-address-of-packed-member;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-maybe-uninitialized;-Wno-missing-braces;-Wno-sign-compare;-Wno-missing-field-initializers;-Wno-unused-parameter;-Wno-format;-Wno-pointer-arith")
    # hw_init.c includes Linux bnx2x_init_ops.h
    set_source_files_properties(hw_init.c hw_sp.c PROPERTIES COMPILE_OPTIONS
        "-Wno-unused-function;-Wno-address-of-packed-member")
endif()

target_include_directories(bnx2x PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${REACTOS_SOURCE_DIR}/sdk/include/reactos/libs/zlib)
# libcntpr: memcmp and friends, which ntoskrnl only exports on x86_64 and arm64
target_link_libraries(bnx2x zlib_solo libcntpr)
add_importlibs(bnx2x ndis ntoskrnl hal)
add_cd_file(TARGET bnx2x DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(bnx2x netbnx2x.inf)

# The firmware of the chip's storm processors and its init tables, unmodified
# from linux-firmware (firmware/README.md)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/bnx2x-e2-7.13.21.0.fw
            DESTINATION reactos/system32/drivers FOR all)

# A test protocol for the offloads, which the stock TCP/IP stack does not use
# (tool/vfio/README.md). Built with the driver, not put on the CD.
add_library(bnx2xtst MODULE tool/ndistest/bnx2xtst.c)
set_module_type(bnx2xtst kernelmodedriver)
add_importlibs(bnx2xtst ndis ntoskrnl hal)
