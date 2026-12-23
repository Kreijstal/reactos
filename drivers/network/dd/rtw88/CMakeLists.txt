#
# rtw88 - Realtek RTL8811CU/RTL8821CU and RTL8814AU USB Wi-Fi, NDIS 6.20
# native-802.11
#
# rtw88/ is Linux rtw88 (drivers/net/wireless/realtek/rtw88: the RTL8821C
# and RTL8814A chip code and tables, mac, phy, fw, efuse, sec, coex, regd,
# the tx/rx descriptor code; GPL-2.0 OR BSD-3-Clause) behind
# rtw88/rtw_compat.h, plus glue.c in place of mac80211 and rtw88's usb.c.  The miniport around it is
# the ar9485 driver's station (MLME, OIDs, SAE, 802.11w, linkmon) on a USB
# transport (usb.c).
#
# tool/host/build-and-run.sh runs everything under rtw88/ on the build host
# against a behavioural model of each chip (tool/host/rtw88_sim.c).
#

add_definitions(
    -DNDIS620_MINIPORT
    -DNDIS_MINIPORT_DRIVER
    -DNDIS_LEGACY_DRIVER=1
    -DNDIS_LEGACY_MINIPORT=1
    -DNTDDI_VERSION=0x06010000)

# The vendored Linux sources, compiled the way Linux compiles them:
# -funsigned-char (Linux has built with it since 6.2) and without the
# warnings upstream code is not written against.
list(APPEND RTW88_HW_SOURCE
    rtw88/bf.c
    rtw88/coex.c
    rtw88/efuse.c
    rtw88/fw.c
    rtw88/glue.c
    rtw88/mac.c
    rtw88/main.c
    rtw88/phy.c
    rtw88/regd.c
    rtw88/rtw8814a.c
    rtw88/rtw8814a_table.c
    rtw88/rtw8821c.c
    rtw88/rtw8821c_table.c
    rtw88/rtw_compat.c
    rtw88/rx.c
    rtw88/sec.c
    rtw88/tx.c
    rtw88/util.c)

list(APPEND SOURCE
    driver.c
    firmware.c
    init.c
    log.c
    mlme.c
    oid.c
    receive.c
    send.c
    usb.c
    rtw88.h
    rtw88/rtw88_hw.h)

add_library(rtw88 MODULE ${SOURCE} ${RTW88_HW_SOURCE} rtw88.rc)
set_module_type(rtw88 kernelmodedriver)

if(NOT MSVC)
    set_source_files_properties(${RTW88_HW_SOURCE} PROPERTIES COMPILE_OPTIONS
        "-funsigned-char;-Wno-pointer-sign;-Wno-address-of-packed-member;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-maybe-uninitialized;-Wno-missing-braces;-Wno-sign-compare;-Wno-missing-field-initializers;-Wno-unused-parameter;-Wno-format;-Wno-pointer-arith")
endif()

target_include_directories(rtw88 PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${REACTOS_SOURCE_DIR}/sdk/lib/drivers/rsna_supplicant)
# 802.11w management frame protection (CCMP, BIP) in software
# libcntpr: the vendored code calls memcmp and friends, which ntoskrnl only
# exports on x86_64 and arm64.
target_link_libraries(rtw88 rsna_supplicant libcntpr)
add_importlibs(rtw88 ndis ntoskrnl hal usbd)
add_cd_file(TARGET rtw88 DESTINATION reactos/system32/drivers FOR all)
add_driver_inf(rtw88 netrtw88.inf)

# The firmware images, unmodified from linux-firmware (firmware/README.md).
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/rtw8821c_fw.bin
            DESTINATION reactos/system32/drivers FOR all)
add_cd_file(FILE ${CMAKE_CURRENT_SOURCE_DIR}/firmware/rtw8814a_fw.bin
            DESTINATION reactos/system32/drivers FOR all)
